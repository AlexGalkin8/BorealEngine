#include "diffuseskyradeonrays.hpp"

#include "adaptiveraysampling.hpp"
#include "diffusescreentrace.hpp"
#include "frametargetresize.hpp"
#include "interface/commandlist.h"
#include "interface/d3d12/d3d12radeonrays.hpp"
#include "interface/gpuresourcemanager.h"
#include "interface/renderdevice.h"
#include "interface/texture.h"
#include "nrddenoiser.hpp"
#include "radeonraysscene.hpp"
#include "pipelinestatemanager.hpp"
#include "rendermeshcache.hpp"
#include "staticmeshdraw.hpp"

#include <engine/core/utility/log.h>
#include <engine/core/utility/profiler.h>
#include <engine/render/debug/gpuprofiler.h>
#include <engine/render/renderer.h>
#include <engine/scene/camera.h>

#include <algorithm>
#include <vector>


namespace render {

namespace {
constexpr uint32_t kRadeonRayStride = 32;
constexpr uint32_t kRadeonFullHitStride = 16;
constexpr uint32_t kMaxBatchRays = 1920 * 1080;
constexpr uint32_t kSkyGroupSize = 8;
using State = EResourceState;

struct SkyBatch
{
	uint32_t width;
	uint32_t height;
	uint32_t rays_per_pixel;
};

struct SkyRayConstants
{
	math::Matrix4x4 inverse_view_projection;
	SkyBatch batch;
	float trace_distance;
	uint32_t jitter_rays;
	uint32_t sample_index;
};

struct SkyFilterConstants
{
	float near_plane;
	float far_plane;
};

static_assert(sizeof(SkyBatch) == 3 * sizeof(uint32_t));
static_assert(sizeof(SkyRayConstants) == 22 * sizeof(uint32_t));
static_assert(sizeof(SkyFilterConstants) == 2 * sizeof(uint32_t));
}  // namespace


struct DiffuseSkyRadeonRays::Buffers
{
	explicit Buffers(GpuResourceManager& resources) : resources(resources) {}
	Buffers(const Buffers&) = delete;
	Buffers& operator=(const Buffers&) = delete;

	IBuffer* allocate(size_t size, uint32_t stride, [[maybe_unused]] const char* name)
	{
		const EBufferUsage usage = EBufferUsage::kUnorderedAccess | EBufferUsage::kStructured;
		IBuffer* buffer = resources.createBuffer({ size, 0, stride, usage });
		if (buffer)
		{
			SET_RENDER_OBJECT_DEBUG_NAME(*buffer, "{}", name);
			owned.push_back(buffer);
		}
		return buffer;
	}

	~Buffers()
	{
		for (IBuffer* buffer : owned)
		{
			resources.releaseBuffer(*buffer);
		}
	}

	GpuResourceManager& resources;
	std::vector<IBuffer*> owned;
};


std::unique_ptr<DiffuseSkyRadeonRays> DiffuseSkyRadeonRays::create(IRenderDevice& device, D3D12RadeonRays& tracer)
{

	ComputePipelineDesc generate_desc{};
	generate_desc.shader_state.shader_name = "gi/diffuse_primary";
	generate_desc.shader_state.addDefine(L"SKY_GENERATE_RAYS", L"1");
	generate_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 3 }, DescriptorRange{ DescriptorType::kUAV, 0, 1 }
	});
	generate_desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(SkyRayConstants) / sizeof(uint32_t));
	IPipelineStateManager& pipelines = device.getPipelineStateManager();
	IPipelineState* generate = pipelines.createPipelineState(generate_desc);

	ComputePipelineDesc resolve_desc{};
	resolve_desc.shader_state.shader_name = generate_desc.shader_state.shader_name;
	resolve_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 3 }, DescriptorRange{ DescriptorType::kUAV, 0, 1 }
	});
	resolve_desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(SkyBatch) / sizeof(uint32_t));
	IPipelineState* resolve = pipelines.createPipelineState(resolve_desc);
	ComputePipelineDesc adaptive_resolve_desc = resolve_desc;
	adaptive_resolve_desc.shader_state.addDefine(L"SKY_ADAPTIVE_RESOLVE", L"1");
	adaptive_resolve_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 4 }, DescriptorRange{ DescriptorType::kUAV, 0, 1 } });
	IPipelineState* adaptive_resolve = pipelines.createPipelineState(adaptive_resolve_desc);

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
	return std::unique_ptr<DiffuseSkyRadeonRays>(
		new DiffuseSkyRadeonRays(device, tracer, *generate, *resolve, *resample, adaptive_resolve));
}


const ITexture* DiffuseSkyRadeonRays::execute(const RadeonRaysSceneGeometry& geometry,
	const scene::Camera& camera, ITexture& depth, const ITexture& normal, const ITexture& geometric_normal,
	const ITexture& radiance, ITexture& output, const ITexture& motion, const MeshMotionFrame& motion_frame,
	const RenderPassSettings& passes, bool share_primary, bool screen_trace, const ITexture* depth_pyramid,
	const PairedPrimaryRays& paired, SharedPrimaryRays& primary)
{
	primary = {};
	IBuffer& bvh = *geometry.bvh;
	const auto [width, height] = getSoftwareGiPixelTraceSize(output.getWidth(), output.getHeight(), passes.software_gi_pixel_resolution);
	const uint32_t rays_per_pixel = std::clamp(passes.software_gi_rays_per_pixel, kSoftwareGiMinRaysPerPixel, kSoftwareGiMaxRaysPerPixel);
	const uint32_t ray_count = width * height * rays_per_pixel;
	const bool pair_primary = share_primary && paired && paired.diffuse.from_sky && paired.diffuse.ray_count == ray_count;
	const bool resample = width != output.getWidth() || height != output.getHeight();
	if ((!pair_primary && !prepareRayBuffers(ray_count)) || (resample && !prepareFilterTarget(width, height, output)))
	{
		return nullptr;
	}
	IBuffer& rays = pair_primary ? *paired.diffuse.rays : *rays_;
	IBuffer& hits = pair_primary ? *paired.diffuse.hits : *hits_;
	if (share_primary && screen_trace && !screen_trace_initialized_)
	{
		screen_trace_ = DiffuseScreenTrace::create(device_);
		screen_trace_initialized_ = true;
	}
	const bool use_screen_trace = share_primary && screen_trace && screen_trace_ && screen_trace_->prepare(ray_count, last_use_);
	const float screen_distance = use_screen_trace ? DiffuseScreenTrace::clampDistance(passes.ssgi_max_trace_distance, depth_pyramid) : 0.0f;
	const float trace_distance = std::max(geometry.trace_distance, std::clamp(passes.diffuse_ibl_sky_trace_distance, 1.0f, 500.0f));
	const bool use_nrd = passes.diffuse_ibl_sky_nrd_relax && prepareNrd(width, height);
	const uint32_t adaptive_block_size = getAdaptiveRayBlockSize(passes.software_gi_pixel_resolution);
	const bool wants_adaptive = adaptive_block_size > 1 && adaptive_resolve_;
	if (wants_adaptive && !adaptive_)
	{
		adaptive_ = AdaptiveRaySampling::create(device_, false);
	}
	const bool use_adaptive = wants_adaptive && adaptive_ && adaptive_->prepare(width, height, last_use_);
	const uint32_t jitter_rays = use_nrd || (passes.software_gi && passes.software_gi_trace_pixels) ? 1u : 0u;
	const SkyHistoryFrame current_frame{
		geometry.version, radiance.getID(), motion_frame.frame_index, rays_per_pixel, trace_distance, jitter_rays, width, height,
		screen_distance, use_screen_trace && depth_pyramid != nullptr, use_adaptive ? adaptive_block_size : 1u
	};
	SkyHistoryFrame expected_history = current_frame;
	--expected_history.frame_index;
	const bool reuse_history = use_nrd && motion_frame.history_valid != 0 && last_sky_frame_ == expected_history;
	const uint32_t sample_index = reuse_history ? history_sample_index_ + 1u : (jitter_rays && !use_nrd ? motion_frame.frame_index : 0u);

	ITexture& trace_target = resample ? *filter_target_ : output;
	ICommandList& commands = device_.acquireCommandList(ECommandListType::kDirect, "Indirect Diffuse/Primary Rays");
	commands.transitionTexture(depth, State::kDepthWrite, State::kShaderResource);
	commands.transitionTexture(trace_target, State::kShaderResource, State::kUnorderedAccess);
	used_this_frame_ = true;
	const uint32_t groups_x = (width + kSkyGroupSize - 1) / kSkyGroupSize;
	const uint32_t groups_y = (height + kSkyGroupSize - 1) / kSkyGroupSize;
	const SkyBatch batch{ width, height, rays_per_pixel };
	bool resolved = true;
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
			commands.transitionBuffer(rays, State::kCommon, State::kUnorderedAccess);
			const SkyRayConstants constants{
				camera.buildInverseViewProjection(camera.getPosition()), batch, trace_distance, jitter_rays, sample_index
			};
			commands.setComputeRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
			commands.dispatch(groups_x, groups_y, 1);
			commands.bufferUavBarrier(rays);
		}
	}
	if (resolved && use_adaptive)
	{
		resolved = adaptive_->classify(commands, camera, depth, normal, geometric_normal, sample_index, adaptive_block_size) &&
			adaptive_->mask(commands, rays, 0, ray_count);
		if (!resolved)
		{
			commands.transitionBuffer(rays, State::kUnorderedAccess, State::kCommon);
		}
	}
	if (resolved && use_screen_trace)
	{
		resolved = screen_trace_->execute(commands, camera, depth, geometric_normal, depth_pyramid, rays, width, height, ray_count, screen_distance);
		if (!resolved)
		{
			commands.transitionBuffer(rays, State::kUnorderedAccess, State::kCommon);
		}
	}
	if (resolved)
	{
		{
			PROFILE_GPU(commands, "Trace unified diffuse closest hits");
			commands.transitionBuffer(bvh, State::kCommon, State::kUnorderedAccess);
			commands.transitionBuffer(hits, State::kCommon, State::kUnorderedAccess);
			// Retain sample-major hits for GI while bounding scratch to one traversal window.
			for (uint32_t first_ray = 0; first_ray < ray_count && resolved; first_ray += kMaxBatchRays)
			{
				const uint32_t count = std::min(kMaxBatchRays, ray_count - first_ray);
				const uint32_t specular_count = pair_primary && first_ray + count == ray_count ? paired.specular.ray_count : 0u;
				resolved = tracer_.trace(commands, bvh, rays, hits, count + specular_count,
					true, ERayTraceStage::kDiffusePrimary, specular_count, first_ray);
			}
			commands.transitionBuffer(bvh, State::kUnorderedAccess, State::kCommon);
			commands.transitionBuffer(rays, State::kUnorderedAccess, State::kShaderResource);
			commands.transitionBuffer(hits, State::kUnorderedAccess, State::kShaderResource);
		}
		if (resolved)
		{
			PROFILE_GPU(commands, "Resolve unified sky misses");
			commands.setPipelineState(use_adaptive ? *adaptive_resolve_ : resolve_);
			const auto rays_srv = DescriptorResource::bufferSRV(&rays, 0, ray_count);
			const auto hits_srv = DescriptorResource::bufferSRV(&hits, 0, ray_count);
			const auto sky_srv = DescriptorResource::textureSRV(&radiance);
			const auto output_uav = DescriptorResource::textureUAV(trace_target);
			if (use_adaptive)
			{
				commands.transitionBuffer(adaptive_->representatives(), State::kCommon, State::kShaderResource);
				commands.setDescriptorSet(0, { rays_srv, hits_srv, sky_srv, DescriptorResource::bufferSRV(&adaptive_->representatives()), output_uav });
			}
			else
			{
				commands.setDescriptorSet(0, { rays_srv, hits_srv, sky_srv, output_uav });
			}
			commands.setComputeRoot32BitConstants(1, sizeof(batch) / sizeof(uint32_t), &batch);
			commands.dispatch(groups_x, groups_y, 1);
			if (use_adaptive)
			{
				commands.transitionBuffer(adaptive_->representatives(), State::kShaderResource, State::kCommon);
			}
			resolved = !commands.hasDescriptorBindingFailure();
		}
		commands.transitionBuffer(rays, State::kShaderResource, State::kCommon);
		commands.transitionBuffer(hits, State::kShaderResource, State::kCommon);
	}
	if (resolved && share_primary)
	{
		primary = { &rays, &hits, 0, ray_count, true };
		primary.screen_hits = use_screen_trace ? screen_trace_->getHits() : nullptr;
		primary.adaptive_samples = use_adaptive ? adaptive_.get() : nullptr;
	}
	commands.transitionTexture(trace_target, State::kUnorderedAccess, State::kShaderResource);
	const ITexture* denoised = nullptr;
	if (resolved && use_nrd)
	{
		PROFILE_GPU(commands, "Filter sky irradiance with NRD RELAX");
		denoised = nrd_->execute(commands, camera, { depth, normal, geometric_normal, motion },
			trace_target, 1u, reuse_history);
		if (denoised && !resample)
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
				commands.transitionTexture(output, State::kShaderResource, State::kUnorderedAccess);
				commands.dispatch(groups_x, (height + kSkyGroupSize - 1) / kSkyGroupSize, 1);
				commands.transitionTexture(output, State::kUnorderedAccess, State::kShaderResource);
			}
		}
	}
	if (resolved && resample)
	{
		PROFILE_GPU(commands, "Resample sky irradiance");
		commands.setPipelineState(resample_);
		commands.setDescriptorSet(0, {
			DescriptorResource::textureSRV(&depth), DescriptorResource::textureSRV(&normal), DescriptorResource::textureSRV(&geometric_normal),
			DescriptorResource::textureSRV(denoised ? denoised : &trace_target), DescriptorResource::textureUAV(output)
		});
		resolved = !commands.hasDescriptorBindingFailure();
		if (resolved)
		{
			const SkyFilterConstants constants{ camera.getNearPlane(), camera.getFarPlane() };
			commands.transitionTexture(output, State::kShaderResource, State::kUnorderedAccess);
			commands.setComputeRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
			commands.dispatch((output.getWidth() + kSkyGroupSize - 1) / kSkyGroupSize,
				(output.getHeight() + kSkyGroupSize - 1) / kSkyGroupSize, 1);
			commands.transitionTexture(output, State::kUnorderedAccess, State::kShaderResource);
		}
	}
	if (resolved && denoised)
	{
		last_sky_frame_ = current_frame;
		history_sample_index_ = sample_index;
	}
	commands.transitionTexture(depth, State::kShaderResource, State::kDepthWrite);
	device_.submitCommandList(commands);
	return resolved ? &output : nullptr;
}


void DiffuseSkyRadeonRays::recordSubmission(FenceValue fence)
{
	if (used_this_frame_ && fence != 0)
	{
		last_use_ = fence;
		used_this_frame_ = false;
	}
}


DiffuseSkyRadeonRays::~DiffuseSkyRadeonRays()
{
	waitForLastUse();
	GpuResourceManager& resources = device_.getResourceManager();
	if (filter_target_)
	{
		resources.releaseTexture(*filter_target_);
	}
}


DiffuseSkyRadeonRays::DiffuseSkyRadeonRays(IRenderDevice& device, D3D12RadeonRays& tracer,
	IPipelineState& generate, IPipelineState& resolve, IPipelineState& resample, IPipelineState* adaptive_resolve)
	: device_(device)
	, tracer_(tracer)
	, generate_(generate)
	, resolve_(resolve)
	, resample_(resample)
	, adaptive_resolve_(adaptive_resolve)
{}


bool DiffuseSkyRadeonRays::prepareRayBuffers(uint32_t ray_count)
{
	if (ray_count <= ray_capacity_)
	{
		return true;
	}
	auto next = std::make_unique<Buffers>(device_.getResourceManager());
	IBuffer* rays = next->allocate(size_t{ray_count} * kRadeonRayStride, kRadeonRayStride, "DiffusePrimaryRays");
	IBuffer* hits = next->allocate(size_t{ray_count} * kRadeonFullHitStride, kRadeonFullHitStride, "DiffusePrimaryHits");
	if (!rays || !hits)
	{
		return false;
	}
	waitForLastUse();
	trace_buffers_ = std::move(next);
	rays_ = rays;
	hits_ = hits;
	ray_capacity_ = ray_count;
	return true;
}


bool DiffuseSkyRadeonRays::prepareFilterTarget(uint32_t width, uint32_t height, const ITexture& output)
{
	if (filter_target_ && filter_target_->getWidth() == width && filter_target_->getHeight() == height)
	{
		return true;
	}

	ITexture::Desc desc = output.getDesc();
	desc.width = width;
	desc.height = height;
	FrameTargetResize targets(device_.getResourceManager());
	targets.allocate(filter_target_, desc, "DiffuseSkyFilterSource");
	waitForLastUse();
	return targets.apply();
}


bool DiffuseSkyRadeonRays::prepareNrd(uint32_t width, uint32_t height)
{
	if (!nrd_initialized_)
	{
		nrd_initialized_ = true;
		nrd_ = NrdDenoiser::createForSky(device_);
		if (nrd_)
		{
			ComputePipelineDesc desc{};
			desc.shader_state.shader_name = "gi/diffuse_primary";
			desc.shader_state.addDefine(L"SKY_UNPACK_NRD", L"1");
			desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
				DescriptorRange{ DescriptorType::kSRV, 0, 3 }, DescriptorRange{ DescriptorType::kUAV, 0, 1 }
			});
			resolve_nrd_ = device_.getPipelineStateManager().createPipelineState(desc);
		}
		if (!resolve_nrd_)
		{
			LOG_WARNING("Diffuse Sky", "NRD RELAX is unavailable for sky lighting.");
		}
	}
	return resolve_nrd_ && nrd_->resize(width, height, last_use_);
}


void DiffuseSkyRadeonRays::waitForLastUse()
{
	if (last_use_ != 0 && !device_.isDirectQueueComplete(last_use_))
	{
		device_.waitForDirectQueue(last_use_);
	}
}

}  // namespace render
