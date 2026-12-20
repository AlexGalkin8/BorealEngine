#include "softwarerays.hpp"

#include "interface/commandlist.h"
#include "interface/d3d12/d3d12radeonrays.hpp"
#include "interface/gpuresourcemanager.h"
#include "interface/renderdevice.h"


namespace render {

SoftwareRayBuffers::~SoftwareRayBuffers()
{
	for (IBuffer* buffer : buffers_)
	{
		resources_.releaseBuffer(*buffer);
	}
}


IBuffer* SoftwareRayBuffers::allocate(uint32_t count, uint32_t stride, [[maybe_unused]] const char* name)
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


bool SoftwareRayBatch::prepare(std::unique_ptr<SoftwareRayBatch>& batch, IRenderDevice& device, uint64_t last_use,
	uint32_t count, bool closest_hit, const char* ray_name, const char* hit_name)
{
	const uint32_t stride = closest_hit ? kSoftwareHitStride : kSoftwareAnyHitStride;
	if (batch && batch->capacity >= count && batch->hit_stride == stride)
	{
		return true;
	}
	auto next = std::make_unique<SoftwareRayBatch>(device.getResourceManager());
	next->rays = next->storage.allocate(count, kSoftwareRayStride, ray_name);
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


bool traceSoftwareRays(D3D12RadeonRays& tracer, ICommandList& commands, IBuffer& geometry, IBuffer& rays, IBuffer& hits,
	uint32_t count, bool closest, ERayTraceStage stage, uint32_t second_count, ERayTraceStage second_stage, IBuffer* csm_results)
{
	using State = EResourceState;
	const auto buffers = { &geometry, &rays, &hits };
	for (IBuffer* buffer : buffers)
	{
		commands.transitionBuffer(*buffer, State::kCommon, State::kUnorderedAccess);
	}
	const bool success = tracer.trace(commands, geometry, rays, hits, count, closest, stage, second_count, 0, second_stage, csm_results);
	for (IBuffer* buffer : buffers)
	{
		commands.transitionBuffer(*buffer, State::kUnorderedAccess, State::kCommon);
	}
	return success;
}

}  // namespace render
