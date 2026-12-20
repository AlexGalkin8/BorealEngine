#include "d3d12radeonrays.hpp"

#include "d3d12buffer.hpp"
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
#include "pipelinestatemanager.hpp"

#include <engine/core/utility/log.h>
#include <engine/math/aabb.h>
#include <engine/render/debug/gpuprofiler.h>

#include <algorithm>
#include <array>
#include <unordered_map>


namespace render {

namespace {

constexpr uint32_t kRadeonSceneTraceGroupSize = 128;

bool isPrimaryRayStage(ERayTraceStage stage)
{
	return stage == ERayTraceStage::kDiffusePrimary || stage == ERayTraceStage::kGiPrimary || stage == ERayTraceStage::kSpecularPrimary;
}

}  // namespace

struct D3D12RadeonRays::Impl
{
	bool prepareSharedTracePipelines(bool world_only)
	{
		for (const bool closest : { false, true })
		{
			for (const bool indirect : { false, true })
			{
				IPipelineState* pipeline = prepareSharedWideTrace(closest, indirect, world_only, false);
				if (!pipeline)
				{
					return false;
				}
			}
		}
		return true;
	}

	IPipelineState* prepareSharedWideTrace(bool closest_hit, bool indirect, bool world_only, bool sample_traversal)
	{
		const size_t index = (closest_hit ? 0u : 1u) | (indirect ? 2u : 0u) | (world_only ? 4u : 0u) |
			(sample_traversal ? 8u : 0u);
		auto*& pipeline = shared_wide_trace_pipelines[index];
		if (!pipeline)
		{
			ComputePipelineDesc desc{};
			desc.shader_state.shader_name = "gi/radeon_shared_wide_trace";
			if (!closest_hit)
			{
				desc.shader_state.addDefine(L"RAY_TRACE_ANY", L"1");
			}
			if (indirect)
			{
				desc.shader_state.addDefine(L"RAY_TRACE_INDIRECT", L"1");
			}
			if (world_only)
			{
				desc.shader_state.addDefine(L"RAY_TRACE_WORLD_SPACE_ONLY", L"1");
			}
			desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, 4);
			for (uint32_t slot = 0; slot < 4; ++slot)
			{
				desc.resource_layout_state[slot + 1] = RootParameter::makeSRVDescriptor(slot);
			}
			for (uint32_t slot = 0; slot < 5; ++slot)
			{
				desc.resource_layout_state[slot + 5] = RootParameter::makeUAVDescriptor(slot);
			}
			if (sample_traversal)
			{
				desc.shader_state.addDefine(L"RAY_TRACE_SAMPLE_TRAVERSAL", L"1");
				desc.resource_layout_state[10] = RootParameter::makeUAVDescriptor(5);
			}
			pipeline = device.getPipelineStateManager().createPipelineState(desc);
		}
		return pipeline;
	}

	void dispatchSharedWideTrace(D3D12CommandList& commands, IPipelineState& pipeline, const RadeonRaysTLAS::Scene& scene, IBuffer& geometry,
		IBuffer& rays, IBuffer& hits, IBuffer& scratch, IBuffer* active_count, uint32_t count, size_t ray_offset, size_t hit_offset,
		bool sample_traversal)
	{
		using State = EResourceState;
		const auto& hierarchy = *scene.hierarchy;
		for (IBuffer* buffer : { hierarchy.nodes.get(), hierarchy.blas.roots.get(), hierarchy.blas.arena.get() })
		{
			commands.transitionBuffer(*buffer, State::kCommon, State::kShaderResource);
		}
		commands.setPipelineState(pipeline);
		auto* native = commands.getD3D12CommandList();
		const uint32_t constants[] = { count, scene.first_world_instance, hierarchy.shared_node_bits, scene.instance_count };
		commands.setComputeRoot32BitConstants(0, 4, constants);
		native->SetComputeRootShaderResourceView(1, getBufferGpuAddress(*hierarchy.nodes));
		native->SetComputeRootShaderResourceView(2, getBufferGpuAddress(*hierarchy.blas.roots));
		native->SetComputeRootShaderResourceView(3, getBufferGpuAddress(*hierarchy.blas.arena));
		native->SetComputeRootShaderResourceView(4, getBufferGpuAddress(*hierarchy.blas.arena) + hierarchy.blas.triangle_offset);
		native->SetComputeRootUnorderedAccessView(5, getBufferGpuAddress(geometry) + hierarchy.transform_offset);
		native->SetComputeRootUnorderedAccessView(6, getBufferGpuAddress(active_count ? *active_count : scratch));
		native->SetComputeRootUnorderedAccessView(7, getBufferGpuAddress(rays) + ray_offset);
		native->SetComputeRootUnorderedAccessView(8, getBufferGpuAddress(hits) + hit_offset);
		native->SetComputeRootUnorderedAccessView(9, getBufferGpuAddress(scratch));
#ifndef BOREAL_DEPLOY
		if (sample_traversal)
		{
			counters.bindTraversalCounters(commands, 10);
		}
#endif
		commands.dispatch((count + kRadeonSceneTraceGroupSize - 1) / kRadeonSceneTraceGroupSize, 1, 1);
		for (IBuffer* buffer : { hierarchy.nodes.get(), hierarchy.blas.roots.get(), hierarchy.blas.arena.get() })
		{
			commands.transitionBuffer(*buffer, State::kShaderResource, State::kCommon);
		}
		commands.bufferUavBarrier(hits);
		commands.bufferUavBarrier(scratch);
	}

	~Impl()
	{
		// Finish outstanding work before destroying scenes, counters, scratch buffers and the SDK.
		if (buffers.getLastFence() != 0)
		{
			device.waitForDirectQueue(buffers.getLastFence());
		}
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
	std::array<IPipelineState*, 16> shared_wide_trace_pipelines{};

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


bool D3D12RadeonRays::getBuildSizes(IBuffer& vertices, IBuffer& indices, uint32_t vertex_count, uint32_t triangle_count,
	size_t& result, size_t& scratch) const
{
	return impl_->blas.getBuildSizes(vertices, indices, vertex_count, triangle_count, result, scratch);
}


bool D3D12RadeonRays::build(ICommandList& commands, IBuffer& vertices, IBuffer& indices, uint32_t vertex_count,
	uint32_t triangle_count, IBuffer& result, IBuffer& scratch, size_t result_offset)
{
	return impl_->blas.build(commands, vertices, indices, vertex_count, triangle_count, result, scratch, result_offset);
}

bool D3D12RadeonRays::copyGeometry(ICommandList& commands, IBuffer& source, size_t source_offset, IBuffer& destination,
	size_t destination_offset, size_t size)
{
	return impl_->blas.copyGeometry(commands, source, source_offset, destination, destination_offset, size);
}

IBuffer* D3D12RadeonRays::buildWideBvh(ICommandList& commands, IBuffer& geometry, uint32_t triangle_count, uint32_t leaf_triangles)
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

bool D3D12RadeonRays::supportsInstancing() const
{
	return impl_->sdk->supportsInstancing();
}

bool D3D12RadeonRays::canBuildSharedScene(size_t instance_count, uint32_t max_triangles_per_blas)
{
	return RadeonRaysBLAS::canBuildShared(instance_count, max_triangles_per_blas);
}

bool D3D12RadeonRays::getSceneBuildSizes(uint32_t instance_count, size_t& result, size_t& scratch) const
{
	return impl_->sdk->getSceneBuildSizes(instance_count, result, scratch);
}

bool D3D12RadeonRays::buildScene(ICommandList& commands, std::span<const RadeonRaysInstance> instances, IBuffer& result,
	IBuffer& scratch, IBuffer& hit_remap, IBuffer* primitive_remap, uint32_t first_world_instance)
{
	if (impl_->wide_scenes.contains(&result) ||
		(first_world_instance != UINT32_MAX && !impl_->prepareSharedTracePipelines(first_world_instance == 0)))
	{
		return false;
	}
	return impl_->tlas.buildScene(commands, instances, result, scratch, hit_remap, primitive_remap, first_world_instance);
}

bool D3D12RadeonRays::updateWideScene(ICommandList& commands, IBuffer& scene, std::span<const RadeonRaysInstance> local_instances,
	std::span<const RadeonRaysInstanceHitRemap> remap, const RadeonRaysSurfaceUpdates* surfaces)
{
	return impl_->tlas.updateWideScene(commands, scene, local_instances, remap, surfaces);
}


void D3D12RadeonRays::releaseScene(IBuffer& result)
{
	impl_->tlas.releaseScene(result);
	impl_->wide_scenes.erase(&result);
}

bool D3D12RadeonRays::trace(ICommandList& commands, IBuffer& geometry, IBuffer& rays, IBuffer& hits, uint32_t ray_count,
	bool closest_hit, [[maybe_unused]] ERayTraceStage stage, uint32_t second_ray_count, uint32_t first_ray,
	[[maybe_unused]] ERayTraceStage second_stage, [[maybe_unused]] IBuffer* csm_results)
{
	// SDK dispatches are ordered on the direct queue and finish with a UAV barrier.
	auto& native = static_cast<D3D12CommandList&>(commands);
	// Radeon Rays 4.1 dispatches 64 rays per group along the X dimension.
	constexpr uint32_t kMaxDispatchRays = 64 * D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION;
	const size_t ray_offset = size_t{first_ray} * rays.getDesc().stride;
	const size_t hit_offset = size_t{first_ray} * hits.getDesc().stride;
	if (native.getType() != ECommandListType::kDirect || ray_count == 0 || ray_count > kMaxDispatchRays ||
		second_ray_count >= ray_count ||
		ray_offset + size_t{ray_count} * rays.getDesc().stride > rays.getDesc().size ||
		hit_offset + size_t{ray_count} * hits.getDesc().stride > hits.getDesc().size)
	{
		return false;
	}
	auto* trace_scratch = impl_->buffers.reserveTraceScratch(*impl_->sdk, ray_count);
	if (!trace_scratch)
	{
		return false;
	}
	IBuffer& scratch = *trace_scratch;
	const bool primary_trace = closest_hit && isPrimaryRayStage(stage) && (second_ray_count == 0 || isPrimaryRayStage(second_stage));
	const bool sort_requested = primary_trace && impl_->sorting_mode == ERaySortingMode::kOriginDirection &&
		impl_->ray_sorting.hasValidBounds();
	const bool compact_any_hit = !closest_hit && impl_->compaction_mode == ERayCompactionMode::kAnyHit;
	const bool prepared = (sort_requested || compact_any_hit) && impl_->ray_compaction.prepare(ray_count);
	const bool sorted = sort_requested && prepared && impl_->ray_sorting.prepare();
	const bool compact = sorted || (compact_any_hit && prepared);
	const auto& compaction = impl_->buffers.getCompaction();
	const auto* scene = impl_->tlas.find(geometry);
	if (scene && !scene->ready)
	{
		return false;
	}
	const auto wide = impl_->wide_scenes.find(&geometry);
	IPipelineState* shared_pipeline = nullptr;
#ifndef BOREAL_DEPLOY
	bool sample_traversal = impl_->counters.prepareTrace(native);
#else
	constexpr bool sample_traversal = false;
#endif
	if (scene && scene->hierarchy)
	{
		const bool world_only = scene->first_world_instance == 0;
		impl_->blas.tryCompact(native, scene->hierarchy->blas);
		shared_pipeline = impl_->prepareSharedWideTrace(closest_hit, compact, world_only, sample_traversal);
#ifndef BOREAL_DEPLOY
		if (!shared_pipeline && sample_traversal)
		{
			sample_traversal = false;
			shared_pipeline = impl_->prepareSharedWideTrace(closest_hit, compact, world_only, false);
		}
#endif
		if (!shared_pipeline)
		{
			LOG_WARNING("Radeon Rays", "Engine traversal unavailable for suballocated BLAS.");
			return false;
		}
	}
	RadeonRaysContext::Trace bindings;
	const auto* scene_handle = !scene ? nullptr : &scene->handle;
	if (!shared_pipeline && wide == impl_->wide_scenes.end())
	{
		auto& sdk = *impl_->sdk;
		if (!scene_handle)
		{
			bindings.geometry = sdk.wrapBuffer(geometry);
		}
		bindings.rays = compact ? sdk.wrapBuffer(*compaction.rays) : sdk.wrapBuffer(rays, ray_offset);
		bindings.hits = compact ? sdk.wrapBuffer(*compaction.hits) : sdk.wrapBuffer(hits, hit_offset);
		bindings.scratch = sdk.wrapBuffer(scratch);
		if (compact)
		{
			bindings.indirect_count = sdk.wrapBuffer(*compaction.count);
		}
		bindings.stream = sdk.wrapCommands(commands);
		if ((!scene_handle && !bindings.geometry) || !bindings.rays || !bindings.hits || !bindings.scratch ||
			!bindings.stream || (compact && !bindings.indirect_count))
		{
			return false;
		}
	}
	using State = EResourceState;
	if (sorted)
	{
		impl_->ray_sorting.sortRays(native, rays, ray_count, ray_offset);
	}
	else if (compact)
	{
		impl_->ray_compaction.compactRays(native, rays, ray_count, ray_offset);
	}
	commands.transitionBuffer(scratch, State::kCommon, State::kUnorderedAccess);
	bool success = true;
	{
		PROFILE_GPU(commands, "BVH traversal");
		if (wide != impl_->wide_scenes.end())
		{
			PROFILE_GPU(commands, wide->second->getName());
			wide->second->trace(native, compact ? *compaction.rays : rays, compact ? *compaction.hits : hits, scratch,
				compact ? compaction.count.get() : nullptr, ray_count, compact ? 0 : ray_offset, compact ? 0 : hit_offset,
				closest_hit);
		}
		else if (shared_pipeline)
		{
			PROFILE_GPU(commands, "Shared Compressed BLAS");
			IBuffer& trace_rays = compact ? *compaction.rays : rays;
			IBuffer& trace_hits = compact ? *compaction.hits : hits;
			impl_->dispatchSharedWideTrace(native, *shared_pipeline, *scene, geometry, trace_rays, trace_hits, scratch,
				compact ? compaction.count.get() : nullptr, ray_count, compact ? 0 : ray_offset, compact ? 0 : hit_offset, sample_traversal);
		}
		else
		{
			success = impl_->sdk->trace(bindings, scene_handle, ray_count, closest_hit);
		}
	}
	// The SDK binds a native compute root signature, bypassing the RHI cache.
	if (scene)
	{
		native.restoreDescriptorHeap();
	}
	else
	{
		native.invalidateComputeBindings();
	}
	commands.transitionBuffer(scratch, State::kUnorderedAccess, State::kCommon);
	if (compact)
	{
		impl_->ray_compaction.scatterHits(native, hits, ray_count, hit_offset, closest_hit, success);
	}
	if (success && closest_hit && scene)
	{
		impl_->tlas.remapSceneHits(native, *scene, hits, ray_count, hit_offset);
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
