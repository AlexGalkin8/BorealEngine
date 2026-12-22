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


// Release through the creating manager. The owner must outlive GPU use and must not outlive the device.
using UniqueBuffer = std::unique_ptr<IBuffer, GpuResourceDeleter>;
using UniqueTexture = std::unique_ptr<ITexture, GpuResourceDeleter>;


// Owns GPU resources. Returned pointers are borrowed until release or device shutdown.
class GpuResourceManager final : public utility::NonCopyable
{
	friend class IRenderDevice;

public:
	[[nodiscard]] UniqueBuffer createUniqueBuffer(const IBuffer::Desc& desc);
	[[nodiscard]] UniqueTexture createUniqueTexture(const ITexture::Desc& desc);

	IBuffer* createBuffer(const IBuffer::Desc& desc);
	ITexture* createTexture(const ITexture::Desc& desc);

	void releaseBuffer(IBuffer& buffer);
	void releaseTexture(ITexture& texture);

	DeferredReleaseQueue& deferredReleases() { return deferred_releases_; }
	void retireBuffer(IBuffer& buffer, FenceValue last_use);
	void retireTexture(ITexture& texture, FenceValue last_use);

	~GpuResourceManager();

private:
	explicit GpuResourceManager(IRenderDevice& render_device);

	IRenderDevice& render_device_;
	std::mutex buffers_mutex_;
	std::vector<std::unique_ptr<IBuffer>> buffers_;
	std::vector<std::unique_ptr<ITexture>> textures_;
	DeferredReleaseQueue deferred_releases_;
};

}  // namespace render
