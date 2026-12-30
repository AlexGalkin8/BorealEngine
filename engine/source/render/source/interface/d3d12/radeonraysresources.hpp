#pragma once

#include "interface/submissionretirement.hpp"

#include <engine/render/interface/gpuresourcemanager.h>

#include <array>


namespace render {

class D3D12RenderDevice;
class RadeonRaysContext;


class RadeonRaysResources final
{
public:
	struct CompactionBuffers
	{
		UniqueBuffer rays;
		UniqueBuffer hits;
		UniqueBuffer indices;
		UniqueBuffer count;

		std::array<IBuffer*, 4> all() const { return { rays.get(), hits.get(), indices.get(), count.get() }; }
	};

	static constexpr uint32_t kSpatialRayBuckets = 8u * 8u * 8u * 16u;

	explicit RadeonRaysResources(D3D12RenderDevice& device);
	RadeonRaysResources(const RadeonRaysResources&) = delete;
	RadeonRaysResources& operator=(const RadeonRaysResources&) = delete;

	IBuffer* reserveTraceScratch(const RadeonRaysContext& sdk, uint32_t ray_count);
	IBuffer* reserveSharedWideStack(uint32_t ray_count);
	bool reserveActiveIndices(uint32_t ray_count);
	bool reserveCompaction(uint32_t ray_count);
	bool reserveSorting();
	const CompactionBuffers& getCompaction() const { return compaction_; }
	IBuffer& getSortBuckets() const { return *sort_buckets_; }

	UniqueBuffer allocate(const IBuffer::Desc& desc, const char* name, EGpuMemoryGroup group = EGpuMemoryGroup::kBVH);
	// The returned buffer is borrowed through the next direct queue submission.
	IBuffer* allocateTemporary(const IBuffer::Desc& desc, const char* name);
	void replace(UniqueBuffer& current, UniqueBuffer next);

	void recordSubmission(FenceValue fence);
	FenceValue getLastFence() const { return retired_.lastSubmission(); }

private:
	IBuffer* reserveTraceBytes(size_t size);
	UniqueBuffer allocateTraceScratch(size_t size);
	void trimTraceScratch();

private:
	D3D12RenderDevice& device_;
	UniqueBuffer trace_scratch_;
	uint32_t sdk_ray_count_ = 0;
	size_t sdk_trace_bytes_ = 0;
	size_t frame_trace_bytes_ = 0;
	size_t trim_target_ = 0;
	uint32_t trim_frames_ = 0;
	CompactionBuffers compaction_;
	uint32_t compaction_capacity_ = 0;
	UniqueBuffer sort_buckets_;
	SubmissionRetirement<UniqueBuffer> retired_;
};

}  // namespace render
