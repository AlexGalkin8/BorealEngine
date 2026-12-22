#include "radeonraysresources.hpp"

#include "d3d12renderdevice.hpp"
#include "radeonrayscontext.hpp"

#include <algorithm>
#include <utility>


namespace render {

RadeonRaysResources::RadeonRaysResources(D3D12RenderDevice& device)
	: device_(device)
{
}


UniqueBuffer RadeonRaysResources::allocate(const IBuffer::Desc& desc, [[maybe_unused]] const char* name, EGpuMemoryGroup group)
{
	auto buffer = device_.getResourceManager().createUniqueBuffer(desc);
	if (buffer)
	{
		SET_RENDER_OBJECT_DEBUG_NAME(*buffer, name);
	}
	return buffer;
}


IBuffer* RadeonRaysResources::allocateTemporary(const IBuffer::Desc& desc, const char* name)
{
	auto buffer = allocate(desc, name);
	auto* borrowed = buffer.get();
	retire(std::move(buffer));
	return borrowed;
}


void RadeonRaysResources::retire(UniqueBuffer buffer)
{
	if (buffer)
	{
		// Earlier command lists in this frame may still reference the old allocation.
		retired_.push_back({ std::move(buffer) });
	}
}


void RadeonRaysResources::replace(UniqueBuffer& current, UniqueBuffer next)
{
	retire(std::move(current));
	current = std::move(next);
}


IBuffer* RadeonRaysResources::reserveTraceScratch(const RadeonRaysContext& sdk, uint32_t ray_count)
{
	if (ray_count <= trace_capacity_)
	{
		return trace_scratch_.get();
	}
	size_t size = 0;
	if (!sdk.getTraceSize(ray_count, size))
	{
		return nullptr;
	}
	auto next = allocate({ size, 0, sizeof(uint32_t), EBufferUsage::kUnorderedAccess }, "RadeonRaysTraceScratch", EGpuMemoryGroup::kRayTracing);
	if (!next)
	{
		return nullptr;
	}
	retire(std::move(trace_scratch_));
	trace_scratch_ = std::move(next);
	trace_capacity_ = ray_count;
	return trace_scratch_.get();
}


bool RadeonRaysResources::reserveCompaction(uint32_t ray_count)
{
	if (ray_count <= compaction_capacity_)
	{
		return true;
	}
	constexpr auto usage = EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess;
	const size_t count = ray_count;
	CompactionBuffers next{
		allocate({ count * 32, 0, 32, usage }, "RadeonRaysCompactedRays", EGpuMemoryGroup::kRayTracing),
		allocate({ count * 16, 0, 16, usage }, "RadeonRaysCompactedHits", EGpuMemoryGroup::kRayTracing),
		allocate({ count * 4, 0, 4, usage }, "RadeonRaysCompactIndices", EGpuMemoryGroup::kRayTracing),
		allocate({ 4, 0, 4, usage }, "RadeonRaysActiveCount", EGpuMemoryGroup::kRayTracing)
	};
	if (!next.rays || !next.hits || !next.indices || !next.count)
	{
		return false;
	}
	retire(std::move(compaction_.rays));
	retire(std::move(compaction_.hits));
	retire(std::move(compaction_.indices));
	retire(std::move(compaction_.count));
	compaction_ = std::move(next);
	compaction_capacity_ = ray_count;
	return true;
}


bool RadeonRaysResources::reserveSorting()
{
	if (!sort_buckets_)
	{
		sort_buckets_ = allocate({ size_t{ kSpatialRayBuckets } * sizeof(uint32_t), 0, sizeof(uint32_t),
			EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess }, "RadeonRaysSortBuckets", EGpuMemoryGroup::kRayTracing);
	}
	return sort_buckets_ != nullptr;
}


void RadeonRaysResources::recordSubmission(FenceValue fence)
{
	if (fence != 0)
	{
		last_fence_ = fence;
	}
	std::erase_if(retired_, [this, fence](RetiredBuffer& entry)
	{
		if (entry.fence == 0)
		{
			entry.fence = fence;
		}
		return entry.fence != 0 && device_.isDirectQueueComplete(entry.fence);
	});
}

}  // namespace render
