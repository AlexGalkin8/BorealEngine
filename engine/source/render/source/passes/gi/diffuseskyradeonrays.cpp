#include "diffuseskyradeonrays.hpp"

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
	uint32_t first_row;
	uint32_t row_count;
	uint32_t rays_per_pixel;
	float trace_distance;
};

struct SkyRayConstants
{
	math::Matrix4x4 inverse_view_projection;
	SkyBatch batch;
	uint32_t trace_width;
	uint32_t receiver_stride;
	uint32_t jitter_rays;
	uint32_t sample_index;
	uint32_t partition_mode;
	uint32_t partition_frame;
};

struct ClipSharedPrimary
{
	uint32_t ray_count;
	float gi_distance;
};

struct SkyFilterConstants
{
	float near_plane;
	float far_plane;
};

static_assert(sizeof(SkyBatch) == 4 * sizeof(uint32_t));
static_assert(sizeof(SkyRayConstants) == 26 * sizeof(uint32_t));
static_assert(sizeof(SkyFilterConstants) == 2 * sizeof(uint32_t));
}  // namespace


struct DiffuseSkyRadeonRays::Buffers
{
	explicit Buffers(GpuResourceManager& resources) : resources(resources) {}
	Buffers(const Buffers&) = delete;
	Buffers& operator=(const Buffers&) = delete;

	IBuffer* allocate(size_t size, uint32_t stride, [[maybe_unused]] const char* name)
	{
		const EBufferUsage usage = EBufferUsage::kUnorderedAccess | (stride ? EBufferUsage::kStructured : EBufferUsage{});
		constexpr uint32_t kNativeBufferStride = sizeof(uint32_t);
		IBuffer* buffer = resources.createBuffer({ size, 0, stride ? stride : kNativeBufferStride, usage });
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
	generate_desc.shader_state.shader_name = "gi/diffuse_sky_visibility";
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
	ComputePipelineDesc resolve_shared_desc = resolve_desc;
	resolve_shared_desc.shader_state.addDefine(L"SKY_RESOLVE_SHARED_PRIMARY", L"1");
	resolve_shared_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 6 }, DescriptorRange{ DescriptorType::kUAV, 0, 1 }
	});
	IPipelineState* resolve_shared = pipelines.createPipelineState(resolve_shared_desc);

	ComputePipelineDesc clip_shared_desc{};
	clip_shared_desc.shader_state.shader_name = generate_desc.shader_state.shader_name;
	clip_shared_desc.shader_state.addDefine(L"SKY_CLIP_SHARED_PRIMARY", L"1");
	clip_shared_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 1 }, DescriptorRange{ DescriptorType::kUAV, 0, 2 }
	});
	clip_shared_desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(ClipSharedPrimary) / sizeof(uint32_t));
	IPipelineState* clip_shared = pipelines.createPipelineState(clip_shared_desc);

	ComputePipelineDesc upsample_desc{};
	upsample_desc.shader_state.shader_name = generate_desc.shader_state.shader_name;
	upsample_desc.shader_state.addDefine(L"SKY_UPSAMPLE", L"1");
	upsample_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 4 }, DescriptorRange{ DescriptorType::kUAV, 0, 1 }
	});
	upsample_desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(SkyFilterConstants) / sizeof(uint32_t));
	IPipelineState* upsample = pipelines.createPipelineState(upsample_desc);
	if (!generate || !resolve || !resolve_shared || !clip_shared || !upsample)
	{
		return nullptr;
	}
	return std::unique_ptr<DiffuseSkyRadeonRays>(
		new DiffuseSkyRadeonRays(device, tracer, *generate, *resolve, *resolve_shared, *clip_shared, *upsample));
}


const ITexture* DiffuseSkyRadeonRays::execute(const RadeonRaysSceneGeometry& geometry,
	const scene::Camera& camera, ITexture& depth, const ITexture& normal, const ITexture& geometric_normal,
	const ITexture& radiance, ITexture& output, uint32_t rays_per_pixel, float trace_distance,
	const ITexture& motion, const MeshMotionFrame& motion_frame, const RenderPassSettings& passes, bool share_primary,
	SharedPrimaryRays& primary)
{
	primary = {};
	IBuffer& bvh = *geometry.bvh;
	const bool half_resolution = passes.diffuse_ibl_sky_half_resolution;
	const uint32_t receiver_stride = half_resolution ? 2u : 1u;
	const uint32_t width = (output.getWidth() + receiver_stride - 1) / receiver_stride;
	const uint32_t height = (output.getHeight() + receiver_stride - 1) / receiver_stride;
	const uint32_t pixel_count = width * height;
	share_primary = share_primary && geometry.vertices && pixel_count <= kMaxBatchRays;
	const auto rays_per_batch = [&](uint32_t count)
	{
		const uint32_t rays_per_row = width * count;
		const uint32_t rows = rays_per_row > 0 ? std::min(height, kMaxBatchRays / rays_per_row) : height;
		return std::pair{ rows, std::max(1u, rows * rays_per_row) };
	};
	if (share_primary && !prepareRayBuffers(rays_per_batch(rays_per_pixel - 1).second, pixel_count))
	{
		share_primary = false;
	}
	const uint32_t remaining_samples = rays_per_pixel - (share_primary ? 1u : 0u);
	const auto [batch_rows, batch_capacity] = rays_per_batch(remaining_samples);
	const bool use_nrd = passes.diffuse_ibl_sky_nrd_relax && prepareNrd(width, height);
	const uint32_t jitter_rays = use_nrd || share_primary ? 1u : 0u;
	const SkyHistoryFrame current_frame{
		geometry.version, radiance.getID(), motion_frame.frame_index, rays_per_pixel, trace_distance, jitter_rays,
		receiver_stride, share_primary
	};
	SkyHistoryFrame expected_history = current_frame;
	--expected_history.frame_index;
	const bool reuse_history = use_nrd && motion_frame.history_valid != 0 && last_sky_frame_ == expected_history;
	const uint32_t sample_index = reuse_history ? history_sample_index_ + 1u : (share_primary && !use_nrd ? motion_frame.frame_index : 0u);
	if (batch_rows == 0 || (half_resolution && !prepareFilterTarget(width, height, output)) ||
		!prepareRayBuffers(batch_capacity, share_primary ? pixel_count : 0))
	{
		return nullptr;
	}

	ITexture& trace_target = half_resolution ? *filter_target_ : output;
	const math::Matrix4x4 inverse_view_projection = camera.buildInverseViewProjection(camera.getPosition());
	ICommandList& commands = device_.acquireCommandList(ECommandListType::kDirect, "Diffuse IBL sky Radeon Rays");
	commands.transitionTexture(depth, State::kDepthWrite, State::kShaderResource);
	commands.transitionTexture(trace_target, State::kShaderResource, State::kUnorderedAccess);
	used_this_frame_ = true;
	bool resolved = true;
	const uint32_t groups_x = (width + kSkyGroupSize - 1) / kSkyGroupSize;
	const auto generate_rays = [&](IBuffer& rays, const SkyBatch& batch, uint32_t partition_mode)
	{
		commands.setPipelineState(generate_);
		commands.setDescriptorSet(0, {
			DescriptorResource::textureSRV(&depth), DescriptorResource::textureSRV(&normal),
			DescriptorResource::textureSRV(&geometric_normal), DescriptorResource::bufferUAV(&rays)
		});
		if (commands.hasDescriptorBindingFailure())
		{
			return false;
		}
		PROFILE_GPU(commands, "Generate sky rays");
		commands.transitionBuffer(rays, State::kCommon, State::kUnorderedAccess);
		const SkyRayConstants constants{
			inverse_view_projection, batch, width, receiver_stride, jitter_rays, sample_index, partition_mode, motion_frame.frame_index
		};
		commands.setComputeRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
		commands.dispatch(groups_x, (batch.row_count + kSkyGroupSize - 1) / kSkyGroupSize, 1);
		commands.bufferUavBarrier(rays);
		return true;
	};
	const auto trace_rays = [&](IBuffer& rays, IBuffer& hits, uint32_t count, bool closest)
	{
		PROFILE_GPU(commands, closest ? "Trace shared closest hits" : "Trace any sky hits");
		for (IBuffer* buffer : { &bvh, &hits, trace_scratch_ })
		{
			commands.transitionBuffer(*buffer, State::kCommon, State::kUnorderedAccess);
		}
		const auto stage = closest ? ERayTraceStage::kSharedPrimary : ERayTraceStage::kDiffuseSky;
		const bool traced = tracer_.trace(commands, bvh, rays, hits, *trace_scratch_, count, closest, stage);
		commands.transitionBuffer(bvh, State::kUnorderedAccess, State::kCommon);
		commands.transitionBuffer(*trace_scratch_, State::kUnorderedAccess, State::kCommon);
		commands.transitionBuffer(rays, State::kUnorderedAccess, State::kShaderResource);
		commands.transitionBuffer(hits, State::kUnorderedAccess, State::kShaderResource);
		return traced;
	};
	bool shared_readable = false;
	if (share_primary)
	{
		const SkyBatch batch{ 0, height, rays_per_pixel, std::max(trace_distance, geometry.trace_distance) };
		if (generate_rays(*shared_rays_, batch, 2))
		{
			resolved = trace_rays(*shared_rays_, *shared_hits_, pixel_count, true);
			shared_readable = true;
			commands.transitionBuffer(*geometry.vertices, State::kCommon, State::kShaderResource);
		}
		else
		{
			resolved = false;
		}
	}

	for (uint32_t row = 0; row < height && resolved; row += batch_rows)
	{
		const SkyBatch batch{ row, std::min(batch_rows, height - row), rays_per_pixel, trace_distance };
		const uint32_t groups_y = (batch.row_count + kSkyGroupSize - 1) / kSkyGroupSize;
		if (remaining_samples != 0)
		{
			if (!generate_rays(*rays_, batch, share_primary ? 1u : 0u))
			{
				resolved = false;
				break;
			}
			resolved = trace_rays(*rays_, *hits_, width * remaining_samples * batch.row_count, false);
		}
		else
		{
			commands.transitionBuffer(*rays_, State::kCommon, State::kShaderResource);
			commands.transitionBuffer(*hits_, State::kCommon, State::kShaderResource);
		}

		if (resolved)
		{
			if (share_primary)
			{
				commands.setPipelineState(resolve_shared_);
				commands.setDescriptorSet(0, {
					DescriptorResource::bufferSRV(rays_), DescriptorResource::bufferSRV(hits_), DescriptorResource::textureSRV(&radiance),
					DescriptorResource::bufferSRV(shared_rays_), DescriptorResource::bufferSRV(shared_hits_),
					DescriptorResource::bufferSRV(geometry.vertices), DescriptorResource::textureUAV(trace_target)
				});
			}
			else
			{
				commands.setPipelineState(resolve_);
				commands.setDescriptorSet(0, {
					DescriptorResource::bufferSRV(rays_), DescriptorResource::bufferSRV(hits_), DescriptorResource::textureSRV(&radiance),
					DescriptorResource::textureUAV(trace_target)
				});
			}
			resolved = !commands.hasDescriptorBindingFailure();
			if (resolved)
			{
				PROFILE_GPU(commands, "Resolve sky irradiance");
				commands.setComputeRoot32BitConstants(1, sizeof(batch) / sizeof(uint32_t), &batch);
				commands.dispatch(groups_x, groups_y, 1);
			}
		}
		commands.transitionBuffer(*rays_, State::kShaderResource, State::kCommon);
		commands.transitionBuffer(*hits_, State::kShaderResource, State::kCommon);
	}
	if (shared_readable)
	{
		if (resolved && trace_distance > geometry.trace_distance)
		{
			PROFILE_GPU(commands, "Clip shared rays to GI distance");
			commands.transitionBuffer(*shared_rays_, State::kShaderResource, State::kUnorderedAccess);
			commands.transitionBuffer(*shared_hits_, State::kShaderResource, State::kUnorderedAccess);
			commands.setPipelineState(clip_shared_);
			commands.setDescriptorSet(0, { DescriptorResource::bufferSRV(geometry.vertices), DescriptorResource::bufferUAV(shared_rays_),
				DescriptorResource::bufferUAV(shared_hits_) });
			const ClipSharedPrimary clip{ pixel_count, geometry.trace_distance };
			commands.setComputeRoot32BitConstants(1, sizeof(clip) / sizeof(uint32_t), &clip);
			commands.dispatch((pixel_count + 63) / 64, 1, 1);
			commands.transitionBuffer(*shared_rays_, State::kUnorderedAccess, State::kCommon);
			commands.transitionBuffer(*shared_hits_, State::kUnorderedAccess, State::kCommon);
			resolved = !commands.hasDescriptorBindingFailure();
		}
		else
		{
			commands.transitionBuffer(*shared_rays_, State::kShaderResource, State::kCommon);
			commands.transitionBuffer(*shared_hits_, State::kShaderResource, State::kCommon);
		}
		commands.transitionBuffer(*geometry.vertices, State::kShaderResource, State::kCommon);
		if (resolved)
		{
			primary = { shared_rays_, shared_hits_ };
		}
	}
	commands.transitionTexture(trace_target, State::kUnorderedAccess, State::kShaderResource);
	const ITexture* denoised = nullptr;
	if (resolved && use_nrd)
	{
		PROFILE_GPU(commands, "Filter sky irradiance with NRD RELAX");
		denoised = nrd_->execute(commands, camera, { depth, normal, geometric_normal, motion },
			trace_target, receiver_stride, reuse_history);
		if (denoised && !half_resolution)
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
	if (resolved && half_resolution)
	{
		PROFILE_GPU(commands, "Upsample sky irradiance");
		commands.setPipelineState(upsample_);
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
	IPipelineState& generate, IPipelineState& resolve, IPipelineState& resolve_shared, IPipelineState& clip_shared,
	IPipelineState& upsample)
	: device_(device)
	, tracer_(tracer)
	, generate_(generate)
	, resolve_(resolve)
	, resolve_shared_(resolve_shared)
	, clip_shared_(clip_shared)
	, upsample_(upsample)
{}


bool DiffuseSkyRadeonRays::prepareRayBuffers(uint32_t ray_count, uint32_t shared_count)
{
	if (ray_count <= ray_capacity_ && shared_count <= shared_capacity_)
	{
		return true;
	}

	ray_count = std::max(ray_capacity_, ray_count);
	shared_count = std::max(shared_capacity_, shared_count);
	const size_t scratch_size = tracer_.getTraceScratchSize(std::max(ray_count, shared_count));
	if (scratch_size == 0)
	{
		return false;
	}
	auto next = std::make_unique<Buffers>(device_.getResourceManager());
	IBuffer* rays = next->allocate(static_cast<size_t>(ray_count) * kRadeonRayStride, kRadeonRayStride, "SkyRadeonRays");
	IBuffer* hits = next->allocate(static_cast<size_t>(ray_count) * sizeof(uint32_t), sizeof(uint32_t), "SkyRadeonHits");
	IBuffer* scratch = next->allocate(scratch_size, 0, "SkyRadeonTraceScratch");
	IBuffer* shared_rays = nullptr;
	IBuffer* shared_hits = nullptr;
	if (shared_count != 0)
	{
		shared_rays = next->allocate(size_t{shared_count} * kRadeonRayStride, kRadeonRayStride, "SharedPrimaryRays");
		shared_hits = next->allocate(size_t{shared_count} * kRadeonFullHitStride, kRadeonFullHitStride, "SharedPrimaryHits");
	}
	if (!rays || !hits || !scratch || (shared_count != 0 && (!shared_rays || !shared_hits)))
	{
		return false;
	}
	waitForLastUse();
	trace_buffers_ = std::move(next);
	rays_ = rays;
	hits_ = hits;
	trace_scratch_ = scratch;
	ray_capacity_ = ray_count;
	shared_capacity_ = shared_count;
	shared_rays_ = shared_rays;
	shared_hits_ = shared_hits;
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
			desc.shader_state.shader_name = "gi/diffuse_sky_visibility";
			desc.shader_state.addDefine(L"SKY_UNPACK_NRD", L"1");
			desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
				DescriptorRange{ DescriptorType::kSRV, 0, 3 }, DescriptorRange{ DescriptorType::kUAV, 0, 1 }
			});
			resolve_nrd_ = device_.getPipelineStateManager().createPipelineState(desc);
		}
		if (!resolve_nrd_)
		{
			LOG_WARNING("Sky Visibility", "NRD RELAX is unavailable for sky lighting.");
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
