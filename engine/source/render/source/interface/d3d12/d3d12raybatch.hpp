#pragma once

#include "d3d12common.hpp"
#include "interface/buffer.h"
#include "interface/commandlist.h"
#include "interface/raytracing.h"


namespace render {

// Both backends address a contiguous range in the original ray and hit buffers.
struct D3D12RayBatchRange
{
	static constexpr uint32_t kGroupSize = 64;
	static constexpr uint32_t kMaxRays = kGroupSize * D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION;

	uint32_t first;
	uint32_t count;
	uint32_t second_count;

	uint32_t groups() const { return (count + kGroupSize - 1) / kGroupSize; }

	bool fits(const IBuffer::Desc& rays, const IBuffer::Desc& hits, bool closest, const IBuffer::Desc* csm) const
	{
		if (!count || count > kMaxRays || second_count >= count || first > UINT32_MAX - count) return false;
		const uint32_t end = first + count;
		const uint32_t hit_stride = closest ? sizeof(RayTracingHit) : sizeof(uint32_t);
		if (rays.stride != sizeof(RayTracingRay) || hits.stride != hit_stride ||
			end > rays.size / sizeof(RayTracingRay) || end > hits.size / hit_stride) return false;
		// Shadow-map results start at zero and cover only the first stage.
		return !csm || (csm->stride == sizeof(uint32_t) && count - second_count <= csm->size / sizeof(uint32_t));
	}
};


inline bool validRayBatch(const RayTraceBatch& batch, bool closest)
{
	if (batch.stage >= ERayTraceStage::kCount || (batch.second_ray_count && batch.second_stage >= ERayTraceStage::kCount)) return false;
	if (&batch.hits == &batch.rays || &batch.hits == &batch.geometry || &batch.rays == &batch.geometry ||
		batch.csm_results == &batch.rays || batch.csm_results == &batch.hits || batch.csm_results == &batch.geometry) return false;
	const auto& rays = batch.rays.getDesc();
	const auto& hits = batch.hits.getDesc();
	constexpr auto uav = EBufferUsage::kUnorderedAccess;
	if ((rays.usage & uav) != uav || (hits.usage & uav) != uav) return false;
	const D3D12RayBatchRange range{ batch.first_ray, batch.ray_count, batch.second_ray_count };
	return range.fits(rays, hits, closest, batch.csm_results ? &batch.csm_results->getDesc() : nullptr);
}


// The graph sees the batch, while each backend manages its own traversal and statistics buffers.
class D3D12RayBatchScope final
{
public:
	D3D12RayBatchScope(ICommandList& commands, const RayTraceBatch& batch, EResourceState geometry_state)
		: commands_(commands)
		, tracker_(commands.getAccessTracker())
	{
		if (!tracker_) return;
		tracker_->buffer(batch.geometry, geometry_state, geometry_state == EResourceState::kUnorderedAccess);
		tracker_->buffer(batch.rays, EResourceState::kUnorderedAccess, true);
		tracker_->buffer(batch.hits, EResourceState::kUnorderedAccess);
		if (batch.csm_results) tracker_->buffer(*batch.csm_results, EResourceState::kCommon);
		commands_.setAccessTracker(nullptr);
	}

	~D3D12RayBatchScope() { commands_.setAccessTracker(tracker_); }
	D3D12RayBatchScope(const D3D12RayBatchScope&) = delete;
	D3D12RayBatchScope& operator=(const D3D12RayBatchScope&) = delete;

private:
	ICommandList& commands_;
	ICommandAccessTracker* tracker_;
};

}  // namespace render
