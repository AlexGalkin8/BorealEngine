#include "d3d12radeonrays.hpp"

#include "d3d12commandlist.hpp"
#include "d3d12common.hpp"
#include "d3d12renderdevice.hpp"
#include "d3d12widebvh.hpp"
#include "radeonraysblas.hpp"
#include "radeonrayscompaction.hpp"
#include "radeonrayscontext.hpp"
#include "radeonraysresources.hpp"
#include "radeonrayssorting.hpp"
#include "radeonraysstats.hpp"
#include "radeonraystlas.hpp"
#include "radeonraystraversal.hpp"

#include <engine/math/aabb.h>
#include <engine/render/debug/gpuprofiler.h>
#include <engine/render/debug/raytracezones.h>

#include <unordered_map>


namespace render {

namespace {

bool isPrimaryRayStage(ERayTraceStage stage)
{
	return stage == ERayTraceStage::kDiffusePrimary || stage == ERayTraceStage::kGiPrimary || stage == ERayTraceStage::kSpecularPrimary;
}

}  // namespace

struct D3D12RadeonRays::Impl
{
	~Impl()
	{
		// Finish outstanding work before destroying scenes, counters, scratch buffers and the SDK.
		device.waitForDirectRelease(buffers.getLastFence());
	}

	D3D12RenderDevice& device;
	// Registered scenes own SDK handles and must be destroyed before the context.
	std::unique_ptr<RadeonRaysContext> sdk;
	RadeonRaysResources buffers{ device };
	ERayCompactionMode compaction_mode = ERayCompactionMode::kDisabled;
	ERaySortingMode sorting_mode = ERaySortingMode::kDisabled;
	RadeonRaysCompaction ray_compaction{ device.getPipelineStateManager(), buffers };
	RadeonRaysSorting ray_sorting{ device.getPipelineStateManager(), buffers };
	std::unordered_map<IBuffer*, std::unique_ptr<D3D12WideBvh>> wide_scenes;
	RadeonRaysTraversal traversal{ device.getPipelineStateManager(), *sdk };

#ifndef BOREAL_DEPLOY
	RadeonRaysStats counters{ device };
	RadeonRaysBLAS blas{ device, *sdk, buffers, counters };
	RadeonRaysTLAS tlas{ device, *sdk, buffers, blas, counters };
#else
	RadeonRaysBLAS blas{ device, *sdk, buffers };
	RadeonRaysTLAS tlas{ device, *sdk, buffers, blas };
#endif
};

#ifndef BOREAL_DEPLOY
void D3D12RadeonRays::beginStats(bool enabled, uint64_t frame, bool sample_traversal)
{
	impl_->counters.beginFrame(enabled, frame, sample_traversal);
}


void D3D12RadeonRays::finishStats()
{
	impl_->counters.finishFrame();
}


const std::optional<RayTraceStats>& D3D12RadeonRays::getStats() const
{
	return impl_->counters.getStats();
}


BvhMemoryStats D3D12RadeonRays::getBufferMemory(const IBuffer& buffer) const
{
	return impl_->counters.getBufferMemory(buffer);
}

void D3D12RadeonRays::fillBvhStats(IBuffer& geometry, BvhStats& stats) const
{
	const auto wide = impl_->wide_scenes.find(&geometry);
	if (wide != impl_->wide_scenes.end())
	{
		wide->second->fillStats(stats);
	}
	impl_->tlas.fillStats(geometry, stats);
}
#endif

std::unique_ptr<D3D12RadeonRays> D3D12RadeonRays::create(IRenderDevice& render_device)
{
	auto* device = dynamic_cast<D3D12RenderDevice*>(&render_device);
	if (!device)
	{
		return nullptr;
	}

	auto sdk = RadeonRaysContext::create(*device);
	if (!sdk)
	{
		return nullptr;
	}
	auto impl = std::unique_ptr<Impl>(new Impl{ *device, std::move(sdk) });
	return std::unique_ptr<D3D12RadeonRays>(new D3D12RadeonRays(std::move(impl)));
}


bool D3D12RadeonRays::getBLASBuildSizes(IBuffer& vertices, IBuffer& indices, uint32_t vertex_count, uint32_t triangle_count,
	size_t& result, size_t& scratch) const
{
	return impl_->blas.getBuildSizes(vertices, indices, vertex_count, triangle_count, result, scratch);
}


bool D3D12RadeonRays::buildBLAS(ICommandList& commands, IBuffer& vertices, IBuffer& indices, uint32_t vertex_count,
	uint32_t triangle_count, IBuffer& result, IBuffer& scratch, size_t result_offset)
{
	return impl_->blas.build(commands, vertices, indices, vertex_count, triangle_count, result, scratch, result_offset);
}

bool D3D12RadeonRays::copyGeometry(ICommandList& commands, IBuffer& source, size_t source_offset, IBuffer& destination,
	size_t destination_offset, size_t size)
{
	return impl_->blas.copyGeometry(commands, source, source_offset, destination, destination_offset, size);
}

IBuffer* D3D12RadeonRays::optimizeBLAS(ICommandList& commands, IBuffer& geometry, uint32_t triangle_count, uint32_t leaf_triangles)
{
	if (impl_->tlas.find(geometry) || impl_->wide_scenes.contains(&geometry))
	{
		return nullptr;
	}
	auto wide = impl_->blas.buildWide(commands, geometry, triangle_count, leaf_triangles);
	if (!wide)
	{
		return nullptr;
	}
	auto* nodes = &wide->getNodes();
	impl_->wide_scenes.emplace(nodes, std::move(wide));
	return nodes;
}

RayTracingCapabilities D3D12RadeonRays::getCapabilities() const
{
	return { impl_->sdk->supportsInstancing(), false };
}

std::optional<SharedBLASLayout> D3D12RadeonRays::getSharedBLASLayout(size_t instance_count, uint32_t max_triangles_per_blas) const
{
	if (!RadeonRaysBLAS::canBuildShared(instance_count, max_triangles_per_blas))
	{
		return std::nullopt;
	}
	return SharedBLASLayout{ RadeonRaysBLAS::kAlignment, RadeonRaysBLAS::kNodeStride };
}

bool D3D12RadeonRays::getTLASBuildSizes(uint32_t instance_count, size_t& result, size_t& scratch) const
{
	return impl_->sdk->getSceneBuildSizes(instance_count, result, scratch);
}

bool D3D12RadeonRays::buildTLAS(ICommandList& commands, std::span<const RayTracingInstance> instances, IBuffer& result,
	IBuffer& scratch, IBuffer& hit_remap, IBuffer* primitive_remap, uint32_t first_world_instance)
{
	if (impl_->wide_scenes.contains(&result) ||
		(first_world_instance != UINT32_MAX && !impl_->traversal.prepareSharedTracePipelines(first_world_instance == 0)))
	{
		return false;
	}
	return impl_->tlas.buildScene(commands, instances, result, scratch, hit_remap, primitive_remap, first_world_instance);
}

bool D3D12RadeonRays::updateTLAS(ICommandList& commands, IBuffer& scene, std::span<const RayTracingInstance> local_instances,
	std::span<const RayTracingInstanceHitRemap> remap, const RayTracingSurfaceUpdates* surfaces)
{
	return impl_->tlas.updateWideScene(commands, scene, local_instances, remap, surfaces);
}


void D3D12RadeonRays::releaseScene(IBuffer& result)
{
	impl_->tlas.releaseScene(result);
	impl_->wide_scenes.erase(&result);
}

bool D3D12RadeonRays::traceClosestHit(ICommandList& commands, const RayTraceBatch& batch)
{
	return trace(commands, batch, true);
}


bool D3D12RadeonRays::traceAnyHit(ICommandList& commands, const RayTraceBatch& batch)
{
	return trace(commands, batch, false);
}


bool D3D12RadeonRays::trace(ICommandList& commands, const RayTraceBatch& batch, bool closest_hit)
{
	const auto& [geometry, rays, hits, ray_count, stage, first_ray, second_ray_count, second_stage, csm_results] = batch;
	if (rays.getDesc().stride != sizeof(RayTracingRay) ||
		hits.getDesc().stride != (closest_hit ? sizeof(RayTracingHit) : sizeof(uint32_t)))
	{
		return false;
	}
	auto& native = static_cast<D3D12CommandList&>(commands);
	if (native.getType() == ECommandListType::kCopy) return false;
	if (auto* tracker = commands.getAccessTracker())
	{
		tracker->buffer(geometry, EResourceState::kUnorderedAccess, true);
		tracker->buffer(rays, EResourceState::kUnorderedAccess, true);
		tracker->buffer(hits, EResourceState::kUnorderedAccess);
		if (csm_results) tracker->buffer(*csm_results, EResourceState::kCommon);
	}
	// SDK dispatches use native root views and manage their internal scratch barriers.
	struct NativeScope
	{
		ICommandList& commands;
		ICommandAccessTracker* tracker;
		~NativeScope() { commands.setAccessTracker(tracker); }
	} scope{ commands, commands.getAccessTracker() };
	commands.setAccessTracker(nullptr);
	// Radeon Rays 4.1 dispatches 64 rays per group along the X dimension.
	constexpr uint32_t kMaxDispatchRays = 64 * D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION;
	const size_t ray_offset = size_t{first_ray} * rays.getDesc().stride;
	const size_t hit_offset = size_t{first_ray} * hits.getDesc().stride;
	if (ray_count == 0 || ray_count > kMaxDispatchRays ||
		second_ray_count >= ray_count ||
		ray_offset + size_t{ray_count} * rays.getDesc().stride > rays.getDesc().size ||
		hit_offset + size_t{ray_count} * hits.getDesc().stride > hits.getDesc().size)
	{
		return false;
	}
	const auto* scene = impl_->tlas.find(geometry);
	if (scene && !scene->ready)
	{
		return false;
	}
	auto* trace_scratch = scene && scene->hierarchy
		? impl_->buffers.reserveSharedWideStack(ray_count)
		: impl_->buffers.reserveTraceScratch(*impl_->sdk, ray_count);
	if (!trace_scratch)
	{
		return false;
	}
	IBuffer& scratch = *trace_scratch;
	const bool primary_trace = closest_hit && isPrimaryRayStage(stage) && (second_ray_count == 0 || isPrimaryRayStage(second_stage));
	const bool sort_requested = primary_trace && impl_->sorting_mode == ERaySortingMode::kOriginDirection &&
		impl_->ray_sorting.hasValidBounds();
	// Secondary closest-hit batches contain holes from rejected paths and shared lighting samples.
	const bool bounce = stage == ERayTraceStage::kGiBounce || stage == ERayTraceStage::kSpecularBounce;
	const bool compact_requested = closest_hit
		? bounce && impl_->compaction_mode == ERayCompactionMode::kAnyHitAndBounces
		: impl_->compaction_mode != ERayCompactionMode::kDisabled;
	// Shared wide traversal can fetch by index and write directly to the original hit slot.
	// Sorted primaries and the SDK still require contiguous ray and hit buffers.
	const bool indexed = compact_requested && scene && scene->hierarchy && impl_->ray_compaction.prepareIndices(ray_count);
	const bool prepared = !indexed && (sort_requested || compact_requested) && impl_->ray_compaction.prepare(ray_count);
	const bool sorted = sort_requested && prepared && impl_->ray_sorting.prepare();
	const bool compact = sorted || (compact_requested && prepared);
	const auto& compaction = impl_->buffers.getCompaction();
	IBuffer* active_count = indexed ? compaction.indices.get() : (compact ? compaction.count.get() : nullptr);
	const auto wide = impl_->wide_scenes.find(&geometry);
	RadeonRaysTraversal::Dispatch trace{
		native, geometry, compact ? *compaction.rays : rays, compact ? *compaction.hits : hits, scratch,
		active_count, ray_count, compact ? 0 : ray_offset, compact ? 0 : hit_offset,
		closest_hit, scene, wide == impl_->wide_scenes.end() ? nullptr : wide->second.get(), indexed
	};
#ifndef BOREAL_DEPLOY
	trace.counters = impl_->counters.prepareTrace(native) ? &impl_->counters : nullptr;
#endif
	if (scene && scene->hierarchy)
	{
		impl_->blas.tryCompact(native, scene->hierarchy->blas);
	}
	// Validate the traversal path before recording any ray sorting or compaction.
	if (!impl_->traversal.prepare(trace))
	{
		return false;
	}
	bool success;
	{
		PROFILE_GPU(commands, rayTraceZone(stage, second_ray_count != 0));
		if (indexed)
		{
			impl_->ray_compaction.compactIndices(native, rays, hits, ray_count, ray_offset, hit_offset, closest_hit);
		}
		else if (sorted)
		{
			impl_->ray_sorting.sortRays(native, rays, ray_count, ray_offset);
		}
		else if (compact)
		{
			impl_->ray_compaction.compactRays(native, rays, ray_count, ray_offset);
		}
		success = impl_->traversal.execute(trace);
		if (indexed)
		{
			native.transitionBuffer(*compaction.indices, EResourceState::kShaderResourceIndirectArgument, EResourceState::kCommon);
		}
		else if (compact)
		{
			impl_->ray_compaction.scatterHits(native, hits, ray_count, hit_offset, closest_hit, success);
			// For sorted shared rays the traversal barrier covers only the temporary hit buffer.
			if (success && trace.shared_pipeline && closest_hit)
			{
				native.bufferUavBarrier(hits);
			}
		}
		// Shared traversal already wrote global primitive IDs, including for sorted rays.
		if (success && closest_hit && scene && !scene->hierarchy)
		{
			impl_->tlas.remapSceneHits(native, *scene, hits, ray_count, hit_offset);
		}
	}
#ifndef BOREAL_DEPLOY
	if (success)
	{
		const uint32_t first_count = ray_count - second_ray_count;
		impl_->counters.countRays(native, rays, hits, first_count, closest_hit, stage, first_ray, csm_results);
		impl_->counters.countRays(native, rays, hits, second_ray_count, closest_hit, second_stage, first_ray + first_count, nullptr);
	}
#endif
	return success;
}


void D3D12RadeonRays::setCompactionMode(ERayCompactionMode mode)
{
	impl_->compaction_mode = mode;
}


void D3D12RadeonRays::setSortingMode(ERaySortingMode mode)
{
	impl_->sorting_mode = mode;
}


void D3D12RadeonRays::setSortingBounds(const math::AABB& bounds)
{
	impl_->ray_sorting.setBounds(bounds);
}

void D3D12RadeonRays::recordSubmission(uint64_t fence)
{
#ifndef BOREAL_DEPLOY
	for (auto& entry : impl_->wide_scenes)
	{
		entry.second->recordSubmission(impl_->device, fence);
	}
#endif
	impl_->tlas.recordSubmission(fence);
#ifndef BOREAL_DEPLOY
	impl_->counters.recordSubmission(fence);
#endif
	impl_->buffers.recordSubmission(fence);
	impl_->sdk->recordSubmission(fence);
}


D3D12RadeonRays::~D3D12RadeonRays() = default;


D3D12RadeonRays::D3D12RadeonRays(std::unique_ptr<Impl> impl)
	: impl_(std::move(impl))
{
}

}  // namespace render
