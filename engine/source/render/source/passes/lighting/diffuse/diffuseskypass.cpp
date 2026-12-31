#include "../../../../../../shaders/shared/diffuse.hlsli"

#include "indirectdiffuse.hpp"
#include "diffuseskypass.hpp"
#include "raytracedgi.hpp"
#include "raytracing/raybatch.hpp"

#include "adaptiveraysampling.hpp"
#include "diffusescreentrace.hpp"
#include "frametargetresize.hpp"
#include "interface/commandlist.h"
#include "interface/raytracing.h"
#include "interface/gpuresourcemanager.h"
#include "interface/renderdevice.h"
#include "rendergraph/rendergraph.hpp"
#include "interface/texture.h"
#include "pipelinestatemanager.hpp"
#include "rendermeshcache.hpp"
#include "staticmeshdraw.hpp"

#include <engine/core/utility/log.h>
#include <engine/core/utility/profiler.h>
#include <engine/render/debug/gpuprofiler.h>
#include <engine/render/renderer.h>
#include <engine/scene/camera.h>

#include <algorithm>
#include <cstdlib>
#include <string_view>
#include <utility>


namespace render {

namespace {
constexpr uint32_t kSkyGroupSize = 8;
using State = EResourceState;
static_assert(sizeof(SkyBatch) == 6 * sizeof(uint32_t));
static_assert(sizeof(DiffuseSkyRayConstants) == 26 * sizeof(uint32_t));
static_assert(sizeof(SkyFilterConstants) == 3 * sizeof(uint32_t));


IPipelineState* createSkyResolve(IPipelineStateManager& pipelines, bool adaptive)
{
	ComputePipelineDesc desc{};
	desc.shader_state.shader_name = "lighting/diffuse/diffuse_primary";
	if (adaptive) desc.shader_state.addDefine(L"SKY_ADAPTIVE_RESOLVE", L"1");
	desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, adaptive ? 4u : 3u }, DescriptorRange{ DescriptorType::kUAV, 0, 1 } });
	desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(SkyBatch) / sizeof(uint32_t));
	return pipelines.createPipelineState(desc);
}
}  // namespace


#ifndef BOREAL_DEPLOY
void DiffuseSkyPass::retryFailedPipelines()
{
	if (!adaptive_resolve_) adaptive_resolve_ = createSkyResolve(device_.getPipelineStateManager(), true);
	if (!screen_trace_) screen_trace_initialized_ = false;
	if (!resolve_nrd_) unpack_initialized_ = false;
}
#endif


std::unique_ptr<DiffuseSkyPass> DiffuseSkyPass::create(IRenderDevice& device, IRayTracing& tracer)
{
	ComputePipelineDesc generate_desc{};
	generate_desc.shader_state.shader_name = "lighting/diffuse/diffuse_primary";
	generate_desc.shader_state.addDefine(L"SKY_GENERATE_RAYS", L"1");
	generate_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 3 }, DescriptorRange{ DescriptorType::kUAV, 0, 1 }
	});
	generate_desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(DiffuseSkyRayConstants) / sizeof(uint32_t));
	IPipelineStateManager& pipelines = device.getPipelineStateManager();
	IPipelineState* generate = pipelines.createPipelineState(generate_desc);

	IPipelineState* resolve = createSkyResolve(pipelines, false);
	IPipelineState* adaptive_resolve = createSkyResolve(pipelines, true);

	ComputePipelineDesc resample_desc{};
	resample_desc.shader_state.shader_name = generate_desc.shader_state.shader_name;
	resample_desc.shader_state.addDefine(L"SKY_RESAMPLE", L"1");
	resample_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 4 }, DescriptorRange{ DescriptorType::kUAV, 0, 1 }
	});
	resample_desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(SkyFilterConstants) / sizeof(uint32_t));
	IPipelineState* resample = pipelines.createPipelineState(resample_desc);
	if (!generate || !resolve || !resample)
	{
		return nullptr;
	}
	return std::unique_ptr<DiffuseSkyPass>(
		new DiffuseSkyPass(device, tracer, *generate, *resolve, *resample, adaptive_resolve));
}


bool DiffuseSkyPass::addPasses(GiGraph& gi, DiffusePrimaryBatches& batches)
{
	auto& graph = gi.targets.graph;
	const auto& size = graph.getTexture(gi.targets.depth)->desc;
	const auto& passes = gi.frame.passes;
	const bool share_primary = gi.requested.share_primary_rays;
	const bool screen_trace = gi.requested.screen_trace_sky;
	const auto [width, height] = getSoftwareGiPixelTraceSize(size.width, size.height, passes.indirect_diffuse.resolution);
	const uint32_t rays_per_pixel = std::clamp(passes.indirect_diffuse.rays_per_pixel, kSoftwareGiMinRaysPerPixel, kSoftwareGiMaxRaysPerPixel);
	const uint32_t pixels = width * height;
	const uint32_t step = raySamplesPerBatch(pixels, rays_per_pixel);
	if (!step) return false;
	const uint32_t capacity = pixels * step;
	const bool pair_primary = share_primary && gi.rays.has_value();
	const bool resample = width != size.width || height != size.height;
	if (screen_trace && !screen_trace_initialized_)
	{
		screen_trace_ = DiffuseScreenTrace::create(device_);
		screen_trace_initialized_ = true;
	}
	const bool use_screen_trace = screen_trace && screen_trace_;
	const bool use_nrd = denoiser_.prepare(device_, width, height, gi.frame.camera.getFarPlane(), last_use_, passes) &&
		prepareSkyUnpack();
	const uint32_t adaptive_block_size = getAdaptiveRayBlockSize(passes.indirect_diffuse.resolution);
	const bool wants_adaptive = adaptive_block_size > 1 && adaptive_resolve_;
	if (wants_adaptive && !adaptive_)
	{
		adaptive_ = AdaptiveRaySampling::create(device_, false);
	}
	const bool use_adaptive = wants_adaptive && adaptive_;
	const uint32_t jitter_rays = use_nrd || passes.indirect_diffuse.software_gi ? 1u : 0u;
	struct SkyState
	{
		SkyHistoryFrame current{};
		uint32_t sample = 0;
		bool reuse = false;
		bool resolved = false;
	};
	const auto state = std::make_shared<SkyState>();
	// Hybrid GI retains only screen hit records across windows until deferred lighting publishes their color.
	const uint32_t screen_count = share_primary ? pixels * rays_per_pixel : capacity;
	const PrimaryScratch scratch(graph, pixels, screen_count, use_adaptive, use_screen_trace, false);
	const auto scene_depth = gi.targets.depth;
	constexpr auto usage = EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess;
	const auto ray_buffer = pair_primary ? *gi.rays
		: graph.createBuffer("DiffusePrimaryRays", { size_t(capacity) * kRayStride, 0, kRayStride, usage }, EGpuMemoryGroup::kGI);
	const auto hit_buffer = pair_primary ? *gi.hits
		: graph.createBuffer("DiffusePrimaryHits", { size_t(capacity) * kRayHitStride, 0, kRayHitStride, usage }, EGpuMemoryGroup::kGI);
	ITexture::Desc desc{};
	desc.format = ETextureFormat::kRGBA32_Float;
	desc.unordered_access = true;
	desc.width = size.width;
	desc.height = size.height;
	const auto sky = graph.createTexture("DiffuseSkyIrradiance", desc, EGpuMemoryGroup::kGI);
	desc.width = width;
	desc.height = height;
	const auto raw = resample ? graph.createTexture("DiffuseSkyFilterSource", desc, EGpuMemoryGroup::kGI) : sky;
	used_this_frame_ = true;
	const uint32_t groups_x = (width + kSkyGroupSize - 1) / kSkyGroupSize;
	const uint32_t groups_y = (height + kSkyGroupSize - 1) / kSkyGroupSize;
	gi.sky = sky;
	if (share_primary)
	{
		gi.rays = ray_buffer;
		gi.hits = hit_buffer;
		gi.diffuse_scratch = scratch;
		gi.diffuse_buffers.push_back(ray_buffer);
		gi.diffuse_buffers.push_back(hit_buffer);
		scratch.appendTo(gi.diffuse_buffers);
	}
	// Paired rays need SSR hits. Hierarchical diffuse traces need the screen pyramid.
	// Neither is available at the start of the sun atlas draw.
	char mode[8]{};
	size_t mode_size = 0;
	const bool allow_async = share_primary && !pair_primary && !gi.requested.ssgi_hierarchy && gi.targets.shadow_atlas &&
		passes.ray_tracing.bvh_mode == ERayTracingBvhMode::kSpatialSharedWide && !tracer_.getCapabilities().hardware_accelerated &&
		getenv_s(&mode_size, mode, sizeof(mode), "BOREAL_ASYNC_GI") == 0 && std::string_view(mode) == "1";
	const float screen_limit = passes.indirect_diffuse.ssgi_max_trace_distance;
	const float minimum_distance = std::clamp(passes.indirect_diffuse.sky_trace_distance, kMinSkyTraceDistance, kMaxSkyTraceDistance);
	const auto add_batch = [=, this, &gi, &graph](uint32_t first)
	{
		const uint32_t count = std::min(step, rays_per_pixel - first);
		const uint32_t ray_count = pixels * count;
		const SkyBatch batch{ width, height, rays_per_pixel, gi.frame.environment.intensity, first, count };
		const bool last = first + count == rays_per_pixel;
		const bool async = allow_async && !first;
		const auto primary = [&](RenderGraphBuilder& builder)
		{
			builder.when([&gi] { return gi.sky_ready; });
			if (async)
			{
				builder.setQueue(ECommandListType::kCompute);
				builder.allowParallelRecording();
				builder.overlapWithWriter(*gi.targets.shadow_atlas);
				builder.read(gi.scene_ready);
			}
			else builder.read(gi.ready);
		};
		const auto world_normal = gi.targets.colors[1];
		const auto face_normal = gi.targets.colors[4];
		if (!graph.addPass("Indirect Diffuse/Primary Rays", [&](RenderGraphBuilder& builder)
		{
			primary(builder);
			builder.read(scene_depth, State::kShaderResource);
			builder.read(world_normal);
			builder.read(face_normal);
			if (gi.requested.ssgi_hierarchy && gi.targets.screen_pyramid) builder.read(*gi.targets.screen_pyramid);
			if (pair_primary || first) builder.read(ray_buffer);
			if (first) scratch.read(builder);
			scratch.write(builder);
			builder.write(ray_buffer);
		}, [=, this, &gi](RenderGraphContext& context)
		{
			auto& resolved = state->resolved;
			if (first && share_primary) gi.frame.sky_result.primary = {};
			if (first && !resolved) return;
			const auto& geometry = gi.scene->geometry();
			const auto& camera = gi.frame.camera;
			const auto& motion_frame = gi.frame.motion;
			const auto& radiance = *gi.frame.environment.environment;
			const auto& depth = context.getTexture(scene_depth);
			const auto& normal = context.getTexture(world_normal);
			const auto& geometric_normal = context.getTexture(face_normal);
			const auto* depth_pyramid = async ? nullptr : gi.receivers->depth_pyramid;
			const float screen_distance = use_screen_trace ? DiffuseScreenTrace::clampDistance(screen_limit, depth_pyramid) : 0.0f;
			const float trace_distance = std::max(geometry.trace_distance, minimum_distance);
			const SkyHistoryFrame current_frame{
				geometry.history_version, radiance.getID(), batch.sky_intensity, motion_frame.frame_index, rays_per_pixel,
				minimum_distance, jitter_rays, width, height,
				screen_distance, use_screen_trace && depth_pyramid != nullptr, use_adaptive ? adaptive_block_size : 1u
			};
			SkyHistoryFrame expected_history = current_frame;
			--expected_history.frame_index;
			const bool reuse_history = use_nrd && motion_frame.history_valid != 0 && last_sky_frame_ == expected_history;
			const uint32_t sample_index = reuse_history ? history_sample_index_ + 1u : (jitter_rays && !use_nrd ? motion_frame.frame_index : 0u);

			state->current = current_frame;
			state->sample = sample_index;
			state->reuse = reuse_history;
			auto& commands = context.commands;
			auto& rays = context.getBuffer(ray_buffer);
			scratch.bind(context, adaptive_.get(), screen_trace_.get(), width, height);
			if (!pair_primary) SET_RENDER_OBJECT_DEBUG_NAME(rays, "DiffusePrimaryRays");
			{
				PROFILE_GPU(commands, "Generate diffuse rays");
				commands.setPipelineState(generate_);
				commands.setDescriptorSet(0, {
					DescriptorResource::textureSRV(&depth), DescriptorResource::textureSRV(&normal),
					DescriptorResource::textureSRV(&geometric_normal), DescriptorResource::bufferUAV(&rays, 0, ray_count)
				});
				resolved = !commands.hasDescriptorBindingFailure();
				if (resolved)
				{
					const DiffuseSkyRayConstants constants{
						camera.buildInverseViewProjection(camera.getPosition()), trace_distance, jitter_rays, sample_index, 0, batch
					};
					commands.setComputeRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
					commands.dispatch(groups_x, groups_y, 1);
				}
			}
			if (resolved && use_adaptive)
			{
				resolved = (first || adaptive_->classify(commands, camera, depth, normal, geometric_normal, sample_index, adaptive_block_size)) &&
					adaptive_->mask(commands, rays, 0, ray_count);
			}
			if (resolved && use_screen_trace)
			{
				resolved = screen_trace_->execute(commands, camera, depth, geometric_normal, depth_pyramid,
					rays, width, height, ray_count, screen_distance, share_primary ? first * pixels : 0u);
			}
		})) return false;

		if (!graph.addPass("Diffuse closest hits", [&](RenderGraphBuilder& builder)
		{
			primary(builder);
			builder.read(ray_buffer);
			if (first && pair_primary) builder.read(hit_buffer);
			builder.write(hit_buffer);
		}, [=, this, &gi](RenderGraphContext& context)
		{
			auto& commands = context.commands;
			auto& resolved = state->resolved;
			if (!resolved) return;
			auto& bvh = *gi.scene->geometry().bvh;
			const auto& paired = gi.frame.paired;
			auto& rays = context.getBuffer(ray_buffer);
			auto& hits = context.getBuffer(hit_buffer);
			if (!pair_primary) SET_RENDER_OBJECT_DEBUG_NAME(hits, "DiffusePrimaryHits");
			{
				PROFILE_GPU(commands, "Trace unified diffuse closest hits");
				// The paired specular tail stays intact while later windows overwrite the diffuse prefix.
				const uint32_t specular_count = pair_primary && !first ? paired.specular.ray_count : 0u;
				resolved = tracer_.traceClosestHit(commands, { bvh, rays, hits, ray_count + specular_count,
					ERayTraceStage::kDiffusePrimary, 0, specular_count });
#ifndef BOREAL_DEPLOY
				if (specular_count) gi.frame.primary_pair_recorded = resolved;
#endif
			}
		})) return false;

		if (!graph.addPass("Sky misses", [&](RenderGraphBuilder& builder)
		{
			builder.when([&gi] { return gi.sky_ready; });
			builder.read(ray_buffer);
			builder.read(hit_buffer);
			scratch.read(builder);
			if (first) builder.read(raw);
			builder.write(raw);
		}, [=, this, &gi](RenderGraphContext& context)
		{
			auto& commands = context.commands;
			auto& rays = context.getBuffer(ray_buffer);
			auto& hits = context.getBuffer(hit_buffer);
			auto& trace_target = context.getTexture(raw);
			auto& resolved = state->resolved;
			const auto& radiance = *gi.frame.environment.environment;
			SET_RENDER_OBJECT_DEBUG_NAME(trace_target, resample ? "DiffuseSkyFilterSource" : "DiffuseSkyIrradiance");
			if (!resolved) return;
			{
				PROFILE_GPU(commands, "Resolve unified sky misses");
				commands.setPipelineState(use_adaptive ? *adaptive_resolve_ : resolve_);
				const auto rays_srv = DescriptorResource::bufferSRV(&rays, 0, ray_count);
				const auto hits_srv = DescriptorResource::bufferSRV(&hits, 0, ray_count);
				const auto sky_srv = DescriptorResource::textureSRV(&radiance);
				const auto output_uav = DescriptorResource::textureUAV(trace_target);
				if (use_adaptive)
				{
					const auto representatives = DescriptorResource::bufferSRV(&adaptive_->representatives());
					commands.setDescriptorSet(0, { rays_srv, hits_srv, sky_srv, representatives, output_uav });
				}
				else
				{
					commands.setDescriptorSet(0, { rays_srv, hits_srv, sky_srv, output_uav });
				}
				commands.setComputeRoot32BitConstants(1, sizeof(batch) / sizeof(uint32_t), &batch);
				commands.dispatch(groups_x, groups_y, 1);
				resolved = !commands.hasDescriptorBindingFailure();
			}
			if (resolved && last && !resample) gi.frame.sky_result.texture = &trace_target;
			if (resolved && share_primary)
			{
				auto& primary = gi.frame.sky_result.primary;
				primary = { &rays, &hits, 0, ray_count, true };
				primary.screen_hits = use_screen_trace ? screen_trace_->getHits() : nullptr;
				primary.adaptive_samples = use_adaptive ? adaptive_.get() : nullptr;
			}
		})) return false;

		if (!last) return true;
		if ((use_nrd || resample) && !graph.addPass("Sky denoise and resample", [&](RenderGraphBuilder& builder)
		{
			builder.when([&gi] { return gi.sky_ready; });
			gi.readReceivers(builder);
			builder.read(raw);
			builder.write(sky);
		}, [=, this, &gi](RenderGraphContext& context)
		{
			auto& commands = context.commands;
			auto& trace_target = context.getTexture(raw);
			auto& output = context.getTexture(sky);
			auto& resolved = state->resolved;
			if (!resolved) return;
			const auto& camera = gi.frame.camera;
			const auto& depth = gi.receivers->depth;
			const auto& normal = gi.receivers->normal;
			const auto& geometric_normal = *gi.receivers->geometric_normal;
			const auto& motion = gi.receivers->motion;
			const ITexture* denoised = nullptr;
			SET_RENDER_OBJECT_DEBUG_NAME(output, "DiffuseSkyIrradiance");
			if (resolved && use_nrd)
			{
				PROFILE_GPU(commands, "Filter sky irradiance with NRD RELAX");
				denoised = denoiser_.filterTexture(commands, camera, { depth, normal, geometric_normal, motion },
					trace_target, state->reuse);
				// Keep RELAX history warm while inspecting its input.
				if (denoised && !resample && gi.frame.plan.view != EDebugRenderView::kDiffuseSkyRaw)
				{
					commands.setPipelineState(*resolve_nrd_);
					commands.setDescriptorSet(0, {
						DescriptorResource::textureSRV(&depth), DescriptorResource::textureSRV(&normal), DescriptorResource::textureSRV(denoised),
						DescriptorResource::textureUAV(output)
					});
					if (commands.hasDescriptorBindingFailure())
					{
						denoised = nullptr;
					}
					else
					{
						commands.dispatch(groups_x, (height + kSkyGroupSize - 1) / kSkyGroupSize, 1);
					}
				}
			}
			if (resolved && resample)
			{
				PROFILE_GPU(commands, "Resample sky irradiance");
				const bool filtered = denoised && gi.frame.plan.view != EDebugRenderView::kDiffuseSkyRaw;
				commands.setPipelineState(resample_);
				commands.setDescriptorSet(0, {
					DescriptorResource::textureSRV(&depth), DescriptorResource::textureSRV(&normal),
					DescriptorResource::textureSRV(&geometric_normal), DescriptorResource::textureSRV(filtered ? denoised : &trace_target),
					DescriptorResource::textureUAV(output)
				});
				resolved = !commands.hasDescriptorBindingFailure();
				if (resolved)
				{
					const SkyFilterConstants constants{ camera.getNearPlane(), camera.getFarPlane(), filtered ? 1u : 0u };
					commands.setComputeRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
					commands.dispatch((output.getWidth() + kSkyGroupSize - 1) / kSkyGroupSize,
						(output.getHeight() + kSkyGroupSize - 1) / kSkyGroupSize, 1);
				}
			}
			if (resolved) gi.frame.sky_result.texture = &output;
			if (resolved && denoised)
			{
				last_sky_frame_ = state->current;
				history_sample_index_ = state->sample;
			}
		})) return false;
		return true;
	};
	if (!add_batch(0)) return false;
	if (step < rays_per_pixel && share_primary)
	{
		batches.add_sky = add_batch;
		batches.step = step;
		batches.samples = rays_per_pixel;
	}
	else
	{
		for (uint32_t first = step; first < rays_per_pixel; first += step)
		{
			if (!add_batch(first)) return false;
		}
	}
	return !gi.frame.plan.preview_sky || graph.markOutput(sky);
}


void DiffuseSkyPass::recordSubmission(FenceValue fence)
{
	denoiser_.recordSubmission(fence);
	if (used_this_frame_ && fence != 0)
	{
		last_use_ = fence;
		used_this_frame_ = false;
	}
}


DiffuseSkyPass::~DiffuseSkyPass()
{
	waitForLastUse();
}


DiffuseSkyPass::DiffuseSkyPass(IRenderDevice& device, IRayTracing& tracer,
	IPipelineState& generate, IPipelineState& resolve, IPipelineState& resample, IPipelineState* adaptive_resolve)
	: device_(device)
	, tracer_(tracer)
	, generate_(generate)
	, resolve_(resolve)
	, resample_(resample)
	, adaptive_resolve_(adaptive_resolve)
{}


bool DiffuseSkyPass::prepareSkyUnpack()
{
	if (!unpack_initialized_)
	{
		unpack_initialized_ = true;
		ComputePipelineDesc desc{};
		desc.shader_state.shader_name = "lighting/diffuse/diffuse_primary";
		desc.shader_state.addDefine(L"SKY_UNPACK_NRD", L"1");
		desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
			DescriptorRange{ DescriptorType::kSRV, 0, 3 }, DescriptorRange{ DescriptorType::kUAV, 0, 1 }
		});
		resolve_nrd_ = device_.getPipelineStateManager().createPipelineState(desc);
		if (!resolve_nrd_)
		{
			LOG_WARNING("Diffuse Sky", "NRD RELAX is unavailable for sky lighting.");
		}
	}
	return resolve_nrd_ != nullptr;
}


void DiffuseSkyPass::waitForLastUse()
{
	if (last_use_ != 0 && !device_.isDirectQueueComplete(last_use_))
	{
		device_.waitForDirectQueue(last_use_);
	}
}

}  // namespace render
