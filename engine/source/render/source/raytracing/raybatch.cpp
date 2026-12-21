#include "raybatch.hpp"

#include "interface/commandlist.h"
#include "interface/gpuresourcemanager.h"
#include "interface/renderdevice.h"


namespace render {

RayBufferStorage::~RayBufferStorage()
{
	for (IBuffer* buffer : buffers_)
	{
		resources_.releaseBuffer(*buffer);
	}
}


IBuffer* RayBufferStorage::allocate(uint32_t count, uint32_t stride, [[maybe_unused]] const char* name)
{
	if (!count || !stride)
	{
		return nullptr;
	}
	const auto usage = EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess;
	IBuffer* buffer = resources_.createBuffer({ size_t{count} * stride, 0, stride, usage });
	if (buffer)
	{
		buffers_.push_back(buffer);
		SET_RENDER_OBJECT_DEBUG_NAME(*buffer, name);
	}
	return buffer;
}


bool RayBatchBuffers::prepare(std::unique_ptr<RayBatchBuffers>& batch, IRenderDevice& device, uint64_t last_use,
	uint32_t count, bool closest_hit, const char* ray_name, const char* hit_name)
{
	const uint32_t stride = closest_hit ? kRayHitStride : kRayAnyHitStride;
	if (batch && batch->capacity >= count && batch->hit_stride == stride)
	{
		return true;
	}
	auto next = std::make_unique<RayBatchBuffers>(device.getResourceManager());
	next->rays = next->storage.allocate(count, kRayStride, ray_name);
	next->hits = next->storage.allocate(count, stride, hit_name);
	if (!next->rays || !next->hits)
	{
		return false;
	}
	if (batch && last_use && !device.isDirectQueueComplete(last_use))
	{
		device.waitForDirectQueue(last_use);
	}
	next->capacity = count;
	next->hit_stride = stride;
	batch = std::move(next);
	return true;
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
