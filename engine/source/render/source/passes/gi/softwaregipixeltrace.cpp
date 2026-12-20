#include "softwaregitraceinternal.hpp"

#include "adaptiveraysampling.hpp"
#include "diffusescreentrace.hpp"
#include "deferredrenderformats.hpp"
#include "nrddenoiser.hpp"
#include "interface/d3d12/d3d12radeonrays.hpp"
#include "interface/gpuresourcemanager.h"
#include "interface/renderdevice.h"
#include "pipelinestatemanager.hpp"

#include <engine/render/debug/gpuprofiler.h>
#include <engine/render/renderer.h>
#include <engine/scene/camera.h>

#include <algorithm>


namespace render {

using namespace pixelgi;


ITexture* SoftwareGiPixelTrace::Buffers::allocateTexture(const char* name)
{
	ITexture::Desc desc{};
	desc.width = width;
	desc.height = height;
	desc.format = kSceneLightingFormat;
	desc.unordered_access = true;
	ITexture* texture = resources.createTexture(desc);
	if (texture)
	{
		SET_RENDER_OBJECT_DEBUG_NAME(*texture, name);
	}
	return texture;
}


SoftwareGiPixelTrace::Buffers::~Buffers()
{
	for (ITexture* texture : { light[0], light[1], surface[0], surface[1] })
	{
		if (texture)
		{
			resources.releaseTexture(*texture);
		}
	}
}


std::unique_ptr<SoftwareGiPixelTrace> SoftwareGiPixelTrace::create(IRenderDevice& device, D3D12RadeonRays& tracer,
	IPipelineState& composite, bool specular)
{
	auto& pipeline_states = device.getPipelineStateManager();
	const auto compute = [&](const char* name, const wchar_t* define, uint32_t srv_count, uint32_t uav_count, uint32_t constants,
		LightingPass lighting = LightingPass::kNone, bool specular_variant = false, bool sky_cache = false, bool hit_cache = false)
	{
		ComputePipelineDesc desc{};
		desc.shader_state.shader_name = name;
		if (define)
		{
			desc.shader_state.addDefine(define, L"1");
		}
		desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
			DescriptorRange{ DescriptorType::kSRV, 0, srv_count }, DescriptorRange{ DescriptorType::kUAV, 0, uav_count } });
		desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, constants);
		if (specular_variant)
		{
			desc.shader_state.addDefine(L"SOFTWARE_GI_SPECULAR", L"1");
		}
		if (sky_cache)
		{
			desc.shader_state.addDefine(L"SOFTWARE_GI_SKY_CACHE", L"1");
		}
		if (lighting != LightingPass::kNone && lighting != LightingPass::kGenerateBounce)
		{
			desc.resource_layout_state[2] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 8, UINT32_MAX } });
			desc.resource_layout_state[3] = RootParameter::makeDescriptorTable({
				DescriptorRange{ DescriptorType::kSRV, 0, specular_variant ? 6u : (lighting == LightingPass::kBounce ? 2u : 3u), 2 } });
		}
		if (lighting == LightingPass::kPrimaryWithBounces)
		{
			desc.shader_state.addDefine(L"SOFTWARE_GI_ACCUMULATED_BOUNCES", L"1");
			desc.resource_layout_state[4] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 1, 1 } });
		}
		if (hit_cache)
		{
			desc.shader_state.addDefine(L"SOFTWARE_GI_HIT_LIGHTING_CACHE", L"1");
			const uint32_t slot = lighting == LightingPass::kPrimaryWithBounces ? 5u : 4u;
			desc.resource_layout_state[slot] = RootParameter::makeDescriptorTable({
				DescriptorRange{ specular_variant ? DescriptorType::kSRV : DescriptorType::kUAV, 0, specular_variant ? 1u : 2u, 3 } });
		}
		return pipeline_states.createPipelineState(desc);
	};
	constexpr uint32_t kFrameConstants = sizeof(FrameConstants) / sizeof(uint32_t);
	constexpr uint32_t kLightConstants = sizeof(SoftwareGiLightingConstants) / sizeof(uint32_t);
	constexpr uint32_t kPixelLightConstants = sizeof(PixelLightingConstants) / sizeof(uint32_t);
	auto* generate = compute("gi/software_gi_pixel_history", L"SOFTWARE_GI_GENERATE_RAYS",
		specular ? 8u : 3u, specular ? 2u : 1u, kFrameConstants, LightingPass::kNone, specular);
	auto* shadow = compute("gi/software_gi_update", L"SOFTWARE_GI_SHADOW_RAYS", 3, 1, kLightConstants);
	auto* csm_shadow = compute("gi/software_gi_sun_shadow", nullptr, 5, 2, sizeof(SunShadowConstants) / sizeof(uint32_t));
	auto* csm_merge = compute("gi/software_gi_sun_shadow", L"SOFTWARE_GI_MERGE_SUN_SHADOW", 1, 1, 1);
	auto* shade = compute("gi/software_gi_update", L"SOFTWARE_GI_PIXEL_RADIANCE", 8, 1, kPixelLightConstants, LightingPass::kPrimary, specular);
	auto* generate_bounce =
		compute("gi/software_gi_update", L"SOFTWARE_GI_BOUNCE_RAYS", 6, 1, sizeof(BounceRayConstants) / sizeof(uint32_t),
			LightingPass::kGenerateBounce);
	auto* shade_bounce = compute("gi/software_gi_update", L"SOFTWARE_GI_BOUNCE_RADIANCE", 8, 1,
		sizeof(BounceLightingConstants) / sizeof(uint32_t), LightingPass::kBounce);
	auto* shade_with_bounces = compute("gi/software_gi_update", L"SOFTWARE_GI_PIXEL_RADIANCE", 8, 1, kPixelLightConstants,
		LightingPass::kPrimaryWithBounces, specular);
	const HitCachePipelines hit_cache{
		compute("gi/software_gi_update", L"SOFTWARE_GI_PIXEL_RADIANCE", 8, 1, kPixelLightConstants,
			LightingPass::kPrimary, specular, false, true),
		compute("gi/software_gi_update", L"SOFTWARE_GI_PIXEL_RADIANCE", 8, 1, kPixelLightConstants,
			LightingPass::kPrimaryWithBounces, specular, false, true)
	};
	constexpr uint32_t kSkyConstants = sizeof(SkyRayConstants) / sizeof(uint32_t);
	auto* generate_sky = compute("gi/software_gi_sky", L"SOFTWARE_GI_GENERATE_SKY_RAYS", 6, 1, kSkyConstants);
	auto* reduce_sky = compute("gi/software_gi_sky", nullptr, 3, 1, kSkyConstants);
	const SkyCachePipelines sky_cache{
		compute("gi/software_gi_sky", L"SOFTWARE_GI_CLAIM_SKY_CACHE", 4, 3, kSkyConstants, LightingPass::kNone, false, true),
		compute("gi/software_gi_sky", L"SOFTWARE_GI_GENERATE_SKY_RAYS", 10, 1, kSkyConstants, LightingPass::kNone, false, true),
		compute("gi/software_gi_sky", nullptr, 9, 2, kSkyConstants, LightingPass::kNone, false, true),
		compute("gi/software_gi_sky", L"SOFTWARE_GI_TERMINAL_SKY", 9, 2, kSkyConstants, LightingPass::kNone, false, true)
	};
	auto* history = compute("gi/software_gi_pixel_history", nullptr, 5, 2, kFrameConstants);

	GraphicsPipelineDesc desc{};
	desc.shader_state.shader_name = "gi/software_gi_pixel_resolve";
	if (specular)
	{
		desc.shader_state.addDefine(L"SOFTWARE_GI_SPECULAR", L"1");
	}
	desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, specular ? 9u : 8u } });
	desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(ResolveConstants) / sizeof(uint32_t));
	desc.output_merger_state.addRenderTarget(kSceneLightingFormat);
	desc.output_merger_state.depth_stencil.depth_enable = false;
	desc.output_merger_state.depth_stencil.depth_write = false;
	auto* resolve = pipeline_states.createPipelineState(desc);
	if (!generate || !shadow || !shade || !generate_bounce || !shade_bounce || !shade_with_bounces || !generate_sky || !reduce_sky || !history || !resolve)
	{
		return nullptr;
	}
	return std::unique_ptr<SoftwareGiPixelTrace>(
		new SoftwareGiPixelTrace(device, tracer, *generate, *shadow, *shade, *generate_bounce, *shade_bounce, *shade_with_bounces,
			*generate_sky, *reduce_sky, sky_cache, hit_cache, *history, *resolve, composite, csm_shadow, csm_merge, specular));
}


SoftwareGiPixelTrace::TraceFrame SoftwareGiPixelTrace::prepareFrame(const SoftwareGiReceivers& receivers, const SoftwareGiLights& lights,
	const SoftwareGiSky& sky, const RenderPassSettings& settings, const SharedPrimaryRays& primary, uint64_t previous_fence,
	SkyBounceCache* sky_cache)
{
	const auto resolution = specular_ ? settings.software_specular_resolution : settings.software_gi_pixel_resolution;
	const auto [trace_width, trace_height] = getSoftwareGiPixelTraceSize(receivers.depth.getWidth(), receivers.depth.getHeight(), resolution);
	const uint32_t pixel_count = trace_width * trace_height;
	if (pixel_count == 0 || !receivers.geometric_normal || (specular_ && !sky.environment))
	{
		return {};
	}
	const uint32_t rays_per_pixel = specular_ ? 1 :
		std::clamp(settings.software_gi_rays_per_pixel, kSoftwareGiMinRaysPerPixel, kSoftwareGiMaxRaysPerPixel);
	const uint32_t rays_per_batch = std::min(rays_per_pixel, kSoftwareRayBatchSize / pixel_count);
	const bool trace_sky = sky.active();
	const bool merge_sky_bounces = trace_sky && (specular_ || settings.software_gi_merge_sky_bounces);
	const bool separate_sky = trace_sky && !merge_sky_bounces;
	const bool use_sky_cache = trace_sky && sky_cache && sky_cache_pipelines_;
	const uint32_t bounce_count = !specular_ && (trace_sky || lights.sun_direction.lengthSq() > 0.0f)
		? std::clamp(settings.software_gi_diffuse_bounces, kSoftwareGiMinDiffuseBounces, kSoftwareGiMaxDiffuseBounces) : 1u;
	const uint32_t bounce_segments = bounce_count - 1 + (merge_sky_bounces ? 1u : 0u);
	const uint32_t ray_capacity = std::max(pixel_count * rays_per_batch, separate_sky ? kSkySamplesPerHit : 1u);
	if (!resize(trace_width, trace_height, ray_capacity, bounce_segments, separate_sky, previous_fence))
	{
		return {};
	}
	const float screen_distance = !specular_ && receivers.diffuse_screen_source
		? DiffuseScreenTrace::clampDistance(settings.ssgi_max_trace_distance, receivers.depth_pyramid) : 0.0f;
	const bool screen_hierarchy = screen_distance > 0.0f && receivers.depth_pyramid;
	const bool screen_reprojection = screen_distance > 0.0f && settings.software_gi_reproject_hits;
	if (previous_rays_per_pixel_ != rays_per_pixel || previous_shared_primary_ != primary.from_sky ||
		previous_bounce_count_ != bounce_count || previous_sky_cache_ != use_sky_cache || previous_merge_sky_bounces_ != merge_sky_bounces ||
		previous_sun_csm_ != settings.software_gi_sun_csm || previous_ssr_fallback_ != (specular_ && receivers.ssr_hits != nullptr) ||
		previous_ssr_hierarchical_ != (specular_ && receivers.ssr_hits != nullptr && receivers.ssr_hierarchical) ||
		previous_screen_distance_ != screen_distance || previous_screen_hierarchy_ != screen_hierarchy ||
		previous_screen_reprojection_ != screen_reprojection || previous_adaptive_block_size_ != getAdaptiveRayBlockSize(resolution))
	{
		invalidateHistory();
	}
	return { pixel_count, rays_per_pixel, rays_per_batch, bounce_count, use_sky_cache, merge_sky_bounces };
}


bool SoftwareGiPixelTrace::generatePrimary(ICommandList& commands, const scene::Camera& camera, const SoftwareGiReceivers& receivers,
	const RenderPassSettings& settings, SharedPrimaryRays& output, float distance, uint32_t sample_offset, uint32_t sample_count,
	uint64_t previous_fence, bool allow_adaptive)
{
	PROFILE_GPU(commands, "Generate rays");
	auto& buffers = *buffers_;
	output.screen_hits = nullptr;
	if (!specular_ && receivers.diffuse_screen_source && !screen_trace_initialized_)
	{
		screen_trace_ = DiffuseScreenTrace::create(device_);
		screen_trace_initialized_ = true;
	}
	const bool use_screen_trace = !specular_ && receivers.diffuse_screen_source && screen_trace_ &&
		screen_trace_->prepare(buffers.ray_capacity, previous_fence);
	const auto resolution = specular_ ? settings.software_specular_resolution : settings.software_gi_pixel_resolution;
	const uint32_t adaptive_block_size = getAdaptiveRayBlockSize(resolution);
	bool classify_adaptive = false;
	if (allow_adaptive && adaptive_block_size > 1 && !output.adaptive_samples)
	{
		if (!adaptive_)
		{
			adaptive_ = AdaptiveRaySampling::create(device_, specular_);
		}
		if (adaptive_ && adaptive_->prepare(buffers.width, buffers.height, previous_fence))
		{
			output.adaptive_samples = adaptive_.get();
			classify_adaptive = true;
		}
	}
	const FrameConstants frame{
		camera.buildInverseViewProjection(camera.getPosition()), camera.getViewProjectionMatrix(), previous_view_projection_,
		buffers.width, buffers.height, sample_offset, 0, distance, sample_count, camera.getPosition(), settings.specular_anti_aliasing ? 1u : 0u,
		specular_ && receivers.ssr_hits ? 1u : 0u
	};
	commands.transitionTexture(receivers.depth, State::kDepthWrite, State::kShaderResource);
	transition(commands, { output.rays }, State::kCommon, State::kUnorderedAccess);
	commands.setPipelineState(generate_);
	const auto rays = DescriptorResource::bufferUAV(output.rays, output.first_ray, output.ray_count);
	if (specular_)
	{
		transition(commands, { buffers.specular_weights }, State::kCommon, State::kUnorderedAccess);
		commands.setDescriptorSet(0, { DescriptorResource::textureSRV(&receivers.depth),
			DescriptorResource::textureSRV(&receivers.normal), DescriptorResource::textureSRV(receivers.geometric_normal),
			DescriptorResource::textureSRV(&receivers.base_color), DescriptorResource::textureSRV(&receivers.material),
			DescriptorResource::textureSRV(&receivers.emissive), DescriptorResource::textureSRV(&receivers.specular),
			DescriptorResource::textureSRV(receivers.ssr_hits ? receivers.ssr_hits : &receivers.specular),
			rays, DescriptorResource::bufferUAV(buffers.specular_weights) });
	}
	else
	{
		commands.setDescriptorSet(0, { DescriptorResource::textureSRV(&receivers.depth), DescriptorResource::textureSRV(&receivers.normal),
			DescriptorResource::textureSRV(receivers.geometric_normal), rays });
	}
	commands.setComputeRoot32BitConstants(1, sizeof(frame) / sizeof(uint32_t), &frame);
	commands.dispatch((buffers.width + 7) / 8, (buffers.height + 7) / 8, 1);
	bool success = !commands.hasDescriptorBindingFailure();
	if (success && output.adaptive_samples)
	{
		const uint32_t frame_sample_count = specular_ ? 1u :
			std::clamp(settings.software_gi_rays_per_pixel, kSoftwareGiMinRaysPerPixel, kSoftwareGiMaxRaysPerPixel);
		success = (!classify_adaptive || output.adaptive_samples->classify(commands, camera, receivers.depth, receivers.normal,
			*receivers.geometric_normal, sample_offset_ / frame_sample_count, adaptive_block_size, specular_ ? &receivers : nullptr)) &&
			output.adaptive_samples->mask(commands, *output.rays, output.first_ray, output.ray_count);
	}
	if (success && use_screen_trace)
	{
		commands.bufferUavBarrier(*output.rays);
		success = screen_trace_->execute(commands, camera, receivers.depth, *receivers.geometric_normal, receivers.depth_pyramid,
			*output.rays, buffers.width, buffers.height, output.ray_count, settings.ssgi_max_trace_distance);
		output.screen_hits = success ? screen_trace_->getHits() : nullptr;
	}
	if (specular_)
	{
		transition(commands, { buffers.specular_weights }, State::kUnorderedAccess, State::kCommon);
	}
	transition(commands, { output.rays }, State::kUnorderedAccess, State::kCommon);
	commands.transitionTexture(receivers.depth, State::kShaderResource, State::kDepthWrite);
	return success && !commands.hasDescriptorBindingFailure();
}


bool SoftwareGiPixelTrace::preparePrimary(ICommandList& commands, const scene::Camera& camera, const SoftwareGiReceivers& receivers,
	const SoftwareGiTraceGeometry& geometry, const SoftwareGiLights& lights, const SoftwareGiSky& sky,
	const RenderPassSettings& settings, SharedPrimaryRays& output, uint64_t previous_fence, SkyBounceCache* sky_cache)
{
	const auto frame = prepareFrame(receivers, lights, sky, settings, output, previous_fence, sky_cache);
	return frame.pixel_count != 0 && frame.pixel_count == output.ray_count &&
		generatePrimary(commands, camera, receivers, settings, output, geometry.distance, sample_offset_, 1, previous_fence);
}


bool SoftwareGiPixelTrace::generateShadowRays(ICommandList& commands, const SoftwareGiTraceGeometry& geometry,
	const SoftwareGiLights& lights, const SharedRayRange& input, const SharedRayRange& output, bool sun)
{
	PROFILE_GPU(commands, "Generate paired shadow rays");
	const auto inputs = { input.rays, input.hits, &geometry.vertices };
	transition(commands, inputs, State::kCommon, State::kShaderResource);
	transition(commands, { output.rays }, State::kCommon, State::kUnorderedAccess);
	commands.setPipelineState(shadow_);
	commands.setDescriptorSet(0, { DescriptorResource::bufferSRV(input.rays, input.first_ray, input.ray_count),
		DescriptorResource::bufferSRV(input.hits, input.first_ray, input.ray_count), DescriptorResource::bufferSRV(&geometry.vertices),
		DescriptorResource::bufferUAV(output.rays, output.first_ray, output.ray_count) });
	const SoftwareGiLightingConstants constants{ lights, 0u, input.ray_count, sun ? 1u : 0u };
	commands.setComputeRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
	commands.dispatch((input.ray_count + 63) / 64, 1, 1);
	transition(commands, { output.rays }, State::kUnorderedAccess, State::kCommon);
	transition(commands, inputs, State::kShaderResource, State::kCommon);
	return !commands.hasDescriptorBindingFailure();
}


bool SoftwareGiPixelTrace::execute(const scene::Camera& camera, const SoftwareGiReceivers& receivers, ITexture& result,
	const SoftwareGiTraceGeometry& geometry, const SoftwareGiLights& lights, const SoftwareGiSky& sky,
	const RenderPassSettings& settings, const SharedPrimaryRays& primary, ITexture* composite_target, uint64_t previous_fence,
	SkyBounceCache* sky_cache, HitLightingCache* hit_cache)
{
	used_screen_trace_ = false;
	used_hit_cache_ = false;
	const TraceFrame config = prepareFrame(receivers, lights, sky, settings, primary, previous_fence, sky_cache);
	if (config.pixel_count == 0)
	{
		return false;
	}

	Execution execution{ *this, *buffers_, config, camera, receivers, geometry, lights, sky, settings, primary, previous_fence,
		sky_cache, hit_cache };
	execution.prepareSun();
	execution.prepareFilter();

	ICommandList& commands = device_.acquireCommandList(ECommandListType::kDirect,
		specular_ ? "Indirect Specular" : "Indirect Diffuse/Surface Lighting");
	execution.beginCaches(commands);
	const bool success = execution.traceBatches(commands) && execution.filter(commands) &&
		execution.resolve(commands, result, composite_target);
	device_.submitCommandList(commands);
	if (!success)
	{
		invalidateHistory();
		return false;
	}

	execution.commitHistory();
	return true;
}


void SoftwareGiPixelTrace::invalidateHistory()
{
	history_valid_ = false;
	sample_offset_ = 0;
}


SoftwareGiPixelTrace::~SoftwareGiPixelTrace() = default;


SoftwareGiPixelTrace::SoftwareGiPixelTrace(IRenderDevice& device, D3D12RadeonRays& tracer, IPipelineState& generate,
	IPipelineState& shadow, IPipelineState& shade, IPipelineState& generate_bounce, IPipelineState& shade_bounce, IPipelineState& shade_with_bounces,
	IPipelineState& generate_sky, IPipelineState& reduce_sky, SkyCachePipelines sky_cache_pipelines, HitCachePipelines hit_cache_pipelines,
	IPipelineState& history,
	IPipelineState& resolve, IPipelineState& composite, IPipelineState* csm_shadow, IPipelineState* csm_merge, bool specular)
	: device_(device)
	, tracer_(tracer)
	, generate_(generate)
	, shadow_(shadow)
	, shade_(shade)
	, generate_bounce_(generate_bounce)
	, shade_bounce_(shade_bounce)
	, shade_with_bounces_(shade_with_bounces)
	, generate_sky_(generate_sky)
	, reduce_sky_(reduce_sky)
	, sky_cache_pipelines_(sky_cache_pipelines)
	, hit_cache_pipelines_(hit_cache_pipelines)
	, history_(history)
	, resolve_(resolve)
	, composite_(composite)
	, csm_shadow_(csm_shadow)
	, csm_merge_(csm_merge)
	, specular_(specular)
{
}


bool SoftwareGiPixelTrace::resize(uint32_t width, uint32_t height, uint32_t ray_capacity, uint32_t bounce_segments, bool trace_sky,
	uint64_t previous_fence)
{
	if (buffers_ && buffers_->width == width && buffers_->height == height && buffers_->ray_capacity == ray_capacity &&
		(buffers_->bounce_paths != nullptr) == (bounce_segments != 0) && (buffers_->bounce_rays[1] != nullptr) == (bounce_segments > 1) &&
		(buffers_->sky_irradiance != nullptr) == trace_sky)
	{
		return true;
	}
	if (width == 0 || height == 0)
	{
		return false;
	}
	auto next = std::make_unique<Buffers>(device_.getResourceManager());
	next->width = width;
	next->height = height;
	next->ray_capacity = ray_capacity;
	next->rays = next->allocateRayBuffer(kSoftwareRayStride, "PixelGiRays");
	next->hits = next->allocateRayBuffer(kSoftwareHitStride, "PixelGiHits");
	next->shadow_rays = next->allocateRayBuffer(kSoftwareRayStride, "PixelGiShadowRays");
	next->shadow_hits = next->allocateRayBuffer(kSoftwareAnyHitStride, "PixelGiShadowHits");
	next->sun_shadow_hits = next->allocateRayBuffer(kSoftwareAnyHitStride, "PixelGiSunShadowHits");
	next->radiance = next->storage.allocate(width * height, 16, "PixelGiRadiance");
	next->light[0] = next->allocateTexture("PixelGiHistoryLight0");
	next->light[1] = next->allocateTexture("PixelGiHistoryLight1");
	next->surface[0] = next->allocateTexture("PixelGiHistorySurface0");
	next->surface[1] = next->allocateTexture("PixelGiHistorySurface1");
	if (!next->rays || !next->hits || !next->shadow_rays || !next->shadow_hits || !next->sun_shadow_hits || !next->radiance ||
		!next->light[0] || !next->light[1] || !next->surface[0] || !next->surface[1])
	{
		return false;
	}
	if (specular_)
	{
		next->specular_weights = next->allocateRayBuffer(16, "SoftwareSpecularWeights");
		if (!next->specular_weights)
		{
			return false;
		}
	}
	if (bounce_segments != 0)
	{
		next->bounce_rays[0] = next->allocateRayBuffer(kSoftwareRayStride, "PixelGiBounceRays0");
		next->bounce_hits[0] = next->allocateRayBuffer(kSoftwareHitStride, "PixelGiBounceHits0");
		next->bounce_paths = next->allocateRayBuffer(6 * sizeof(float), "PixelGiBouncePaths");
		if (!next->bounce_rays[0] || !next->bounce_hits[0] || !next->bounce_paths)
		{
			return false;
		}
		if (bounce_segments > 1)
		{
			next->bounce_rays[1] = next->allocateRayBuffer(kSoftwareRayStride, "PixelGiBounceRays1");
			next->bounce_hits[1] = next->allocateRayBuffer(kSoftwareHitStride, "PixelGiBounceHits1");
			if (!next->bounce_rays[1] || !next->bounce_hits[1])
			{
				return false;
			}
		}
	}
	if (trace_sky)
	{
		next->sky_irradiance = next->allocateRayBuffer(16, "PixelGiSkyIrradiance");
		if (!next->sky_irradiance)
		{
			return false;
		}
	}
	if (buffers_ && previous_fence != 0)
	{
		device_.waitForDirectQueue(previous_fence);
	}
	buffers_ = std::move(next);
	invalidateHistory();
	return true;
}


bool SoftwareGiPixelTrace::trace(ICommandList& commands, IBuffer& geometry, IBuffer& rays, IBuffer& hits, uint32_t ray_count, bool closest,
	ERayTraceStage stage, IBuffer* csm_results)
{
	[[maybe_unused]] const bool bounce = stage == ERayTraceStage::kGiBounce || stage == ERayTraceStage::kSpecularBounce;
	PROFILE_GPU(commands, closest ? "Trace closest hits" : (bounce ? "Trace terminal sky visibility" : "Trace shadow hits"));
	return traceSoftwareRays(tracer_, commands, geometry, rays, hits, ray_count, closest, stage, 0,
		ERayTraceStage::kSpecularPrimary, csm_results);
}

}  // namespace render
