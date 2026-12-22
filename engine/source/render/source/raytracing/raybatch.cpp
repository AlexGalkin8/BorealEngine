#include "raybatch.hpp"

#include "interface/commandlist.h"
#include "interface/renderdevice.h"

#include <algorithm>
#include <utility>


namespace render {

IBuffer* RayBufferStorage::allocate(uint32_t count, uint32_t stride, [[maybe_unused]] const char* name)
{
	if (!count || !stride)
	{
		return nullptr;
	}
	const auto usage = EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess;
	auto buffer = resources_.createUniqueBuffer({ size_t{count} * stride, 0, stride, usage }, EGpuMemoryGroup::kRayTracing);
	if (!buffer)
	{
		return nullptr;
	}
	SET_RENDER_OBJECT_DEBUG_NAME(*buffer, name);
	return buffers_.emplace_back(std::move(buffer)).get();
}


bool RayBatchBuffers::prepare(std::unique_ptr<RayBatchBuffers>& batch, IRenderDevice& device, uint64_t last_use,
	uint32_t count, bool closest_hit, const char* ray_name, const char* hit_name)
{
	const uint32_t stride = closest_hit ? kRayHitStride : kRayAnyHitStride;
	const bool fits = batch && batch->capacity >= count && batch->hit_stride == stride;
	if (fits)
	{
		batch->requested_ = std::max(batch->requested_, count);
		if (batch->oversized_frames_ < kRetentionFrames || count > batch->capacity / 2)
		{
			return true;
		}
	}
	auto next = std::make_unique<RayBatchBuffers>(device.getResourceManager());
	next->rays = next->storage.allocate(count, kRayStride, ray_name);
	next->hits = next->storage.allocate(count, stride, hit_name);
	if (!next->rays || !next->hits)
	{
		// A failed opportunistic shrink must not interrupt tracing.
		if (fits) batch->oversized_frames_ = 0;
		return fits;
	}
	device.getResourceManager().deferredReleases().retire(std::move(batch), last_use);
	next->requested_ = count;
	next->capacity = count;
	next->hit_stride = stride;
	batch = std::move(next);
	return true;
}


void RayBatchBuffers::recordSubmission(std::unique_ptr<RayBatchBuffers>& batch, IRenderDevice& device, FenceValue fence)
{
	if (!batch || !fence) return;

	if (batch->requested_)
	{
		batch->last_use_ = fence;
		batch->idle_frames_ = 0;
		batch->oversized_frames_ = batch->requested_ <= batch->capacity / 2 ? batch->oversized_frames_ + 1 : 0;
		batch->requested_ = 0;
	}
	else if (++batch->idle_frames_ >= kRetentionFrames)
	{
		const auto last_use = batch->last_use_;
		device.getResourceManager().deferredReleases().retire(std::move(batch), last_use);
	}
}


bool traceRayBatch(IRayTracing& tracer, ICommandList& commands, IBuffer& geometry, IBuffer& rays, IBuffer& hits,
	uint32_t count, bool closest, ERayTraceStage stage, uint32_t second_count, ERayTraceStage second_stage, IBuffer* csm_results)
{
	using State = EResourceState;
	const auto buffers = { &geometry, &rays, &hits };
	for (IBuffer* buffer : buffers)
	{
		commands.transitionBuffer(*buffer, State::kCommon, State::kUnorderedAccess);
	}
	const RayTraceBatch batch{ geometry, rays, hits, count, stage, 0, second_count, second_stage, csm_results };
	const bool success = closest ? tracer.traceClosestHit(commands, batch) : tracer.traceAnyHit(commands, batch);
	for (IBuffer* buffer : buffers)
	{
		commands.transitionBuffer(*buffer, State::kUnorderedAccess, State::kCommon);
	}
	return success;
}

}  // namespace render
