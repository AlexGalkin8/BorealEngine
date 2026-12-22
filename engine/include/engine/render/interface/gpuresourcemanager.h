#pragma once

#include "buffer.h"
#include "deferredreleasequeue.h"
#include "texture.h"

#include <array>
#include <memory>
#include <mutex>
#include <vector>

namespace render {
class IRenderDevice;
class GpuResourceManager;


struct GpuResourceDeleter
{
	GpuResourceManager* manager = nullptr;

	void operator()(IBuffer* buffer) const noexcept;
	void operator()(ITexture* texture) const noexcept;
};


// Attribute shared resources to the subsystem that owns the allocation, once per resource.
enum class EGpuMemoryGroup : uint8_t
{
	kOther,
	kGeometry,
	kMaterials,
	kEnvironment,
	kFrame,
	kCulling,
	kLighting,
	kShadows,
	kAO,
	kGI,
	kReflections,
	kBVH,
	kRayTracing,
	kDenoising,
	kPostprocess,
	kUI,
	kCount
};

#ifndef BOREAL_DEPLOY
struct GpuMemoryEntry
{
	EGpuMemoryGroup group;
	uint64_t id;
	uint64_t bytes;
	std::string name;
	uint32_t width = 0;
	uint32_t height = 0;
	uint32_t mip_count = 0;
	FenceValue retirement_fence = 0;
};


using GpuMemoryTotals = std::array<uint64_t, static_cast<size_t>(EGpuMemoryGroup::kCount)>;

struct GpuMemoryPeak
{
	uint64_t bytes = 0;
	FenceValue last_submission = 0;
	GpuMemoryTotals group_peaks{};
	std::vector<GpuMemoryEntry> entries;
};
#endif


// Move-only owner that releases the buffer through its creating manager on reset or destruction.
// It does not wait for the GPU. Move it into DeferredReleaseQueue if submitted work still uses the buffer.
using UniqueBuffer = std::unique_ptr<IBuffer, GpuResourceDeleter>;

// Move-only owner that releases the texture through its creating manager on reset or destruction.
// It does not wait for the GPU. Move it into DeferredReleaseQueue if submitted work still uses the texture.
using UniqueTexture = std::unique_ptr<ITexture, GpuResourceDeleter>;


// Resource owners must be destroyed before the manager. Raw pointers are borrowed views.
class GpuResourceManager final : public utility::NonCopyable
{
	friend class IRenderDevice;
	friend struct GpuResourceDeleter;

public:
	[[nodiscard]] UniqueBuffer createUniqueBuffer(const IBuffer::Desc& desc, EGpuMemoryGroup group = EGpuMemoryGroup::kOther);
	[[nodiscard]] UniqueTexture createUniqueTexture(const ITexture::Desc& desc, EGpuMemoryGroup group = EGpuMemoryGroup::kOther);

#ifndef BOREAL_DEPLOY
	// Sample on the render thread. Retired resources remain visible until their fence completes and the queue collects them.
	std::vector<GpuMemoryEntry> getGpuMemoryBreakdown() const;
	GpuMemoryPeak getGpuMemoryPeak() const;
	void resetGpuMemoryPeaks();
#endif

	DeferredReleaseQueue& deferredReleases() { return deferred_releases_; }

	~GpuResourceManager();

private:
	explicit GpuResourceManager(IRenderDevice& render_device);

	void releaseBuffer(IBuffer& buffer);
	void releaseTexture(ITexture& texture);

	IRenderDevice& render_device_;
	mutable std::mutex resources_mutex_;
#ifndef BOREAL_DEPLOY
	void trackAllocation(internal::IResource& resource, EGpuMemoryGroup group);
	void trackRelease(const internal::IResource& resource, const ITexture::Desc* desc);
	void capturePeak();
	static GpuMemoryEntry describe(const internal::IResource& resource, const ITexture::Desc* desc);
	void appendResources(std::vector<GpuMemoryEntry>& entries, uint64_t serial) const;

	uint64_t live_bytes_ = 0;
	uint64_t allocation_serial_ = 0;
	uint64_t peak_serial_ = 0;
	GpuMemoryTotals live_groups_{};
	GpuMemoryPeak peak_;
#endif
	std::vector<std::unique_ptr<IBuffer>> buffers_;
	std::vector<std::unique_ptr<ITexture>> textures_;
	DeferredReleaseQueue deferred_releases_;
};

}  // namespace render
