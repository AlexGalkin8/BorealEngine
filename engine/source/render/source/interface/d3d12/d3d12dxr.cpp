#include "d3d12dxr.hpp"

#include "d3d12buffer.hpp"
#include "d3d12commandlist.hpp"
#include "d3d12raybatch.hpp"
#include "d3d12raypipelines.hpp"
#include "d3d12raysurfaceupdate.hpp"
#include "d3d12renderdevice.hpp"
#include "interface/raytracingselection.hpp"
#include "pipelinestatemanager.hpp"

#include <engine/render/debug/gpuprofiler.h>
#include <engine/render/debug/raytracezones.h>


namespace render {

namespace {

bool validRemap(const IBuffer& buffer, size_t count, size_t stride)
{
	const auto& desc = buffer.getDesc();
	return desc.stride == stride && desc.size / stride >= count && desc.size / stride <= UINT32_MAX &&
		desc.size % stride == 0 && (desc.usage & EBufferUsage::kStructured) != EBufferUsage{} &&
		(desc.usage & (EBufferUsage::kCpuWrite | EBufferUsage::kCpuRead | EBufferUsage::kConstant)) == EBufferUsage{};
}

}  // namespace


std::unique_ptr<D3D12Dxr> D3D12Dxr::create(IRenderDevice& render_device, std::string& failure)
{
	auto* device = dynamic_cast<D3D12RenderDevice*>(&render_device);
	if (!device)
	{
		failure = "DXR requires a D3D12 device";
		return nullptr;
	}
	failure = dxrSupportFailure(device->getInfo().ray_tracing);
	if (!failure.empty()) return nullptr;

	const auto pipelines = createDxrPipelines(device->getPipelineStateManager(), failure);
	if (!pipelines) return nullptr;
	return std::unique_ptr<D3D12Dxr>(new D3D12Dxr(*device, pipelines->visibility, pipelines->closest_hit, pipelines->surface_update));
}


D3D12Dxr::~D3D12Dxr()
{
#ifndef BOREAL_DEPLOY
	// Readbacks can still be queued after the last scene was released.
	device_.waitForDirectRelease(last_submission_);
#endif
}


bool D3D12Dxr::getBLASBuildSizes(IBuffer& vertices, IBuffer& indices, uint32_t vertex_count, uint32_t triangle_count,
	size_t& result, size_t& scratch) const
{
	return acceleration_.getBLASBuildSizes(vertices, indices, vertex_count, triangle_count, result, scratch);
}


bool D3D12Dxr::buildBLAS(ICommandList& commands, IBuffer& vertices, IBuffer& indices, uint32_t vertex_count, uint32_t triangle_count,
	IBuffer& result, IBuffer& scratch, size_t result_offset)
{
	return acceleration_.buildBLAS(commands, vertices, indices, vertex_count, triangle_count, result, scratch, result_offset);
}


bool D3D12Dxr::getTLASBuildSizes(uint32_t instance_count, size_t& result, size_t& scratch) const
{
	return acceleration_.getTLASBuildSizes(instance_count, result, scratch);
}


bool D3D12Dxr::buildTLAS(ICommandList& commands, std::span<const RayTracingInstance> instances, IBuffer& result, IBuffer& scratch,
	IBuffer& hit_remap, IBuffer* primitive_remap, uint32_t first_world_instance)
{
	if (first_world_instance != UINT32_MAX || !validRemap(hit_remap, instances.size(), sizeof(RayTracingInstanceHitRemap)) ||
		(primitive_remap && !validRemap(*primitive_remap, 1, sizeof(uint32_t))) ||
		&scratch == &hit_remap || &scratch == primitive_remap) return false;
	return acceleration_.buildTLAS(commands, instances, result, scratch, &hit_remap, primitive_remap);
}


bool D3D12Dxr::updateTLAS(ICommandList& commands, IBuffer& scene, std::span<const RayTracingInstance> instances,
	std::span<const RayTracingInstanceHitRemap> remap, const RayTracingSurfaceUpdates* surfaces)
{
	// The native TLAS retains its original hit mapping. A change of winding or geometry requires a new scene.
	const bool update_surfaces = surfaces && !surfaces->draws.empty();
	if (remap.size() != instances.size() || (update_surfaces && !validateRaySurfaceUpdates(*surfaces, remap))) return false;
	if (!acceleration_.updateTLAS(commands, scene, instances)) return false;
	if (update_surfaces)
	{
		recordRaySurfaceUpdates(static_cast<D3D12CommandList&>(commands), surface_update_, *surfaces, instances, remap);
	}
	return true;
}


void D3D12Dxr::releaseScene(IBuffer& scene)
{
	acceleration_.releaseScene(scene);
}


bool D3D12Dxr::traceClosestHit(ICommandList& commands, const RayTraceBatch& batch)
{
	return trace(commands, batch, true);
}


bool D3D12Dxr::traceAnyHit(ICommandList& commands, const RayTraceBatch& batch)
{
	return trace(commands, batch, false);
}


void D3D12Dxr::recordSubmission(FenceValue fence)
{
	acceleration_.recordSubmission(fence);
#ifndef BOREAL_DEPLOY
	if (fence) last_submission_ = fence;
	counters_.recordSubmission(fence);
#endif
}


#ifndef BOREAL_DEPLOY
void D3D12Dxr::beginStats(bool enabled, uint64_t frame, bool)
{
	// Hardware traversal exposes no software node-visit counters.
	counters_.beginFrame(enabled, frame, false);
}


void D3D12Dxr::finishStats()
{
	counters_.finishFrame();
}


const std::optional<RayTraceStats>& D3D12Dxr::getStats() const
{
	return counters_.getStats();
}


BvhMemoryStats D3D12Dxr::getBufferMemory(const IBuffer& buffer) const
{
	return counters_.getBufferMemory(buffer);
}


void D3D12Dxr::fillBvhStats(IBuffer& geometry, BvhStats& stats) const
{
	if (const auto* scene = acceleration_.find(geometry))
	{
		stats.instance_count = scene->instance_count;
		const auto* scratch = acceleration_.getUpdateScratch(geometry);
		stats.update_scratch = scratch ? counters_.getBufferMemory(*scratch) : BvhMemoryStats{};
	}
}
#endif


D3D12Dxr::D3D12Dxr(D3D12RenderDevice& device, IPipelineState& visibility, IPipelineState& closest, IPipelineState& surface_update)
	: device_(device)
	, visibility_(visibility)
	, closest_(closest)
	, surface_update_(surface_update)
	, acceleration_(device)
#ifndef BOREAL_DEPLOY
	, counters_(device)
#endif
{
}


bool D3D12Dxr::trace(ICommandList& commands, const RayTraceBatch& batch, bool closest)
{
	auto& list = static_cast<D3D12CommandList&>(commands);
	const auto* scene = acceleration_.find(batch.geometry);
	if (list.getType() != ECommandListType::kDirect || !scene || !validRayBatch(batch, closest)) return false;
	const auto aliases = [&](IBuffer* buffer)
	{
		return buffer && (buffer == &batch.rays || buffer == &batch.hits || buffer == batch.csm_results);
	};
	if (aliases(scene->hit_remap) || aliases(scene->primitive_remap)) return false;

	using State = EResourceState;
	D3D12RayBatchScope scope(commands, batch, State::kShaderResource);
#ifndef BOREAL_DEPLOY
	counters_.prepareTrace(list);
#endif
	{
		PROFILE_GPU(commands, rayTraceZone(batch.stage, batch.second_ray_count != 0));
		list.trackAccelerationStructure(batch.geometry);
		if (closest)
		{
			list.requireBufferState(*scene->hit_remap, State::kShaderResource);
			if (scene->primitive_remap) list.requireBufferState(*scene->primitive_remap, State::kShaderResource);
		}
		list.setPipelineState(closest ? closest_ : visibility_);
		const auto primitive_count = scene->primitive_remap ? scene->primitive_remap->getDesc().size / sizeof(uint32_t) : 0;
		const uint32_t constants[] = { batch.ray_count, batch.first_ray, scene->instance_count, static_cast<uint32_t>(primitive_count) };
		list.setComputeRoot32BitConstants(0, 4, constants);
		auto* native = list.getD3D12CommandList();
		native->SetComputeRootShaderResourceView(1, getBufferGpuAddress(batch.geometry));
		native->SetComputeRootUnorderedAccessView(2, getBufferGpuAddress(batch.rays));
		native->SetComputeRootUnorderedAccessView(3, getBufferGpuAddress(batch.hits));
		if (closest)
		{
			const auto& primitives = scene->primitive_remap ? *scene->primitive_remap : *scene->hit_remap;
			native->SetComputeRootShaderResourceView(4, getBufferGpuAddress(*scene->hit_remap));
			native->SetComputeRootShaderResourceView(5, getBufferGpuAddress(primitives));
		}
		const D3D12RayBatchRange range{ batch.first_ray, batch.ray_count, batch.second_ray_count };
		list.dispatch(range.groups(), 1, 1);
		list.bufferUavBarrier(batch.hits);
		if (closest)
		{
			list.requireBufferState(*scene->hit_remap, State::kCommon);
			if (scene->primitive_remap) list.requireBufferState(*scene->primitive_remap, State::kCommon);
		}
	}
#ifndef BOREAL_DEPLOY
	counters_.countBatch(list, batch, closest);
#endif
	return true;
}

}  // namespace render
