#include "radeonraysresources.hpp"

#include "d3d12renderdevice.hpp"
#include "radeonrayscontext.hpp"
#include "../../../../../shaders/shared/ray_traversal.hlsli"

#include <algorithm>
#include <utility>


namespace render {

RadeonRaysResources::RadeonRaysResources(D3D12RenderDevice& device)
	: device_(device)
{
}


UniqueBuffer RadeonRaysResources::allocate(const IBuffer::Desc& desc, [[maybe_unused]] const char* name, EGpuMemoryGroup group)
{
	auto buffer = device_.getResourceManager().createUniqueBuffer(desc, group);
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
	retired_.retire(std::move(buffer));
	return borrowed;
}


void RadeonRaysResources::replace(UniqueBuffer& current, UniqueBuffer next)
{
	retired_.retire(std::move(current));
	current = std::move(next);
}


IBuffer* RadeonRaysResources::reserveTraceScratch(const RadeonRaysContext& sdk, uint32_t ray_count)
{
	if (!ray_count) return nullptr;
	if (ray_count != sdk_ray_count_)
	{
		size_t size = 0;
		if (!sdk.getTraceSize(ray_count, size)) return nullptr;
		sdk_trace_bytes_ = size;
		sdk_ray_count_ = ray_count;
	}
	return reserveTraceBytes(sdk_trace_bytes_);
}


IBuffer* RadeonRaysResources::reserveSharedWideStack(uint32_t ray_count)
{
	// Stack rows below the spill threshold are allocated in group shared memory.
	static_assert(kSharedWideLocalStackSize < kWideStackCapacity);
	constexpr size_t kOverflowWords = kWideStackCapacity - kSharedWideLocalStackSize;
	if (!ray_count) return nullptr;
	return reserveTraceBytes(kOverflowWords * sizeof(uint32_t) * std::min(ray_count, kSharedWideStackSlots));
}


bool RadeonRaysResources::reserveActiveIndices(uint32_t ray_count)
{
	// Indexed traversal stores a count, indirect dispatch arguments and the original batch indices.
	// Sorting and SDK compaction can reuse the same storage for their inverse mapping.
	const size_t bytes = (size_t{ ray_count } + kRayIndexHeaderWords) * sizeof(uint32_t);
	if (compaction_.indices && compaction_.indices->getDesc().size >= bytes)
	{
		return true;
	}
	constexpr auto usage = EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess;
	auto indices = allocate({ bytes, 0, sizeof(uint32_t), usage }, "RadeonRaysCompactIndices", EGpuMemoryGroup::kRayTracing);
	if (!indices)
	{
		return false;
	}
	replace(compaction_.indices, std::move(indices));
	return true;
}


bool RadeonRaysResources::reserveCompaction(uint32_t ray_count)
{
	if (ray_count <= compaction_capacity_)
	{
		return true;
	}
	constexpr auto usage = EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess;
	const size_t count = ray_count;
	auto rays = allocate({ count * 32, 0, 32, usage }, "RadeonRaysCompactedRays", EGpuMemoryGroup::kRayTracing);
	auto hits = allocate({ count * 16, 0, 16, usage }, "RadeonRaysCompactedHits", EGpuMemoryGroup::kRayTracing);
	auto active_count = allocate({ 4, 0, 4, usage }, "RadeonRaysActiveCount", EGpuMemoryGroup::kRayTracing);
	if (!rays || !hits || !active_count || !reserveActiveIndices(ray_count))
	{
		return false;
	}
	replace(compaction_.rays, std::move(rays));
	replace(compaction_.hits, std::move(hits));
	replace(compaction_.count, std::move(active_count));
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
	if (fence)
	{
		trimTraceScratch();
		frame_trace_bytes_ = 0;
	}
	retired_.recordSubmission(device_, fence);
}


UniqueBuffer RadeonRaysResources::allocateTraceScratch(size_t size)
{
	return allocate({ size, 0, sizeof(uint32_t), EBufferUsage::kUnorderedAccess }, "RadeonRaysTraceScratch", EGpuMemoryGroup::kRayTracing);
}


void RadeonRaysResources::trimTraceScratch()
{
	// Measure the largest request across all traces on this submission. Avoid resizing on transient dips.
	constexpr uint32_t kTrimFrames = 30;
	if (!trace_scratch_ || frame_trace_bytes_ > trace_scratch_->getDesc().size / 2)
	{
		trim_frames_ = 0;
		return;
	}
	if (trim_target_ != frame_trace_bytes_)
	{
		trim_target_ = frame_trace_bytes_;
		trim_frames_ = 0;
	}
	if (++trim_frames_ < kTrimFrames) return;
	trim_frames_ = 0;
	// The current submission can still reference the larger buffer. Retire it under the same fence.
	if (!trim_target_) retired_.retire(std::move(trace_scratch_));
	else if (auto smaller = allocateTraceScratch(trim_target_)) replace(trace_scratch_, std::move(smaller));
}


// Both traversal paths reuse the same allocation. A wider SDK requirement can grow
// the buffer even when the new batch has fewer rays than the preceding shared trace.
IBuffer* RadeonRaysResources::reserveTraceBytes(size_t size)
{
	if (!trace_scratch_ || trace_scratch_->getDesc().size < size)
	{
		auto next = allocateTraceScratch(size);
		if (!next) return nullptr;
		replace(trace_scratch_, std::move(next));
	}
	frame_trace_bytes_ = std::max(frame_trace_bytes_, size);
	return trace_scratch_.get();
}


}  // namespace render
