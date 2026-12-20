#pragma once

#include <engine/render/interface/buffer.h>

#include <array>
#include <memory>
#include <vector>


namespace render {

class D3D12RenderDevice;
class GpuResourceManager;
class RadeonRaysContext;


class RadeonRaysResources final
{
	struct ReleaseBuffer
	{
		GpuResourceManager* manager = nullptr;
		void operator()(IBuffer* buffer) const;
	};

public:
	using Buffer = std::unique_ptr<IBuffer, ReleaseBuffer>;

	struct CompactionBuffers
	{
		Buffer rays;
		Buffer hits;
		Buffer indices;
		Buffer count;

		std::array<IBuffer*, 4> all() const { return { rays.get(), hits.get(), indices.get(), count.get() }; }
	};

	static constexpr uint32_t kSpatialRayBuckets = 8u * 8u * 8u * 16u;

	explicit RadeonRaysResources(D3D12RenderDevice& device);
	RadeonRaysResources(const RadeonRaysResources&) = delete;
	RadeonRaysResources& operator=(const RadeonRaysResources&) = delete;

	IBuffer* reserveTraceScratch(const RadeonRaysContext& sdk, uint32_t ray_count);
	bool reserveCompaction(uint32_t ray_count);
	bool reserveSorting();
	const CompactionBuffers& getCompaction() const { return compaction_; }
	IBuffer& getSortBuckets() const { return *sort_buckets_; }

	Buffer allocate(const IBuffer::Desc& desc, const char* name);
	// The returned buffer is borrowed through the next direct queue submission.
	IBuffer* allocateTemporary(const IBuffer::Desc& desc, const char* name);
	void replace(Buffer& current, Buffer next);

	void recordSubmission(FenceValue fence);
	FenceValue getLastFence() const { return last_fence_; }

private:
	void retire(Buffer buffer);

	struct RetiredBuffer
	{
		Buffer buffer;
		FenceValue fence = 0;
	};

	D3D12RenderDevice& device_;
	Buffer trace_scratch_;
	uint32_t trace_capacity_ = 0;
	CompactionBuffers compaction_;
	uint32_t compaction_capacity_ = 0;
	Buffer sort_buckets_;
	std::vector<RetiredBuffer> retired_;
	FenceValue last_fence_ = 0;
};

}  // namespace render
