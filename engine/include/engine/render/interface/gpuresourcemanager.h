#pragma once

#include "buffer.h"
#include "deferredreleasequeue.h"
#include "texture.h"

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
	[[nodiscard]] UniqueBuffer createUniqueBuffer(const IBuffer::Desc& desc);
	[[nodiscard]] UniqueTexture createUniqueTexture(const ITexture::Desc& desc);

	DeferredReleaseQueue& deferredReleases() { return deferred_releases_; }

	~GpuResourceManager();

private:
	explicit GpuResourceManager(IRenderDevice& render_device);

	void releaseBuffer(IBuffer& buffer);
	void releaseTexture(ITexture& texture);

	IRenderDevice& render_device_;
	std::mutex buffers_mutex_;
	std::vector<std::unique_ptr<IBuffer>> buffers_;
	std::vector<std::unique_ptr<ITexture>> textures_;
	DeferredReleaseQueue deferred_releases_;
};

}  // namespace render
