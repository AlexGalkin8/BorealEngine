#include "interface/gpuresourcemanager.h"
#include "interface/renderdevice.h"

#include <algorithm>


namespace render {

void GpuResourceDeleter::operator()(IBuffer* buffer) const noexcept
{
	manager->releaseBuffer(*buffer);
}


void GpuResourceDeleter::operator()(ITexture* texture) const noexcept
{
	manager->releaseTexture(*texture);
}


UniqueBuffer GpuResourceManager::createUniqueBuffer(const IBuffer::Desc& desc)
{
	return UniqueBuffer(createBuffer(desc), GpuResourceDeleter{ this });
}


UniqueTexture GpuResourceManager::createUniqueTexture(const ITexture::Desc& desc)
{
	return UniqueTexture(createTexture(desc), GpuResourceDeleter{ this });
}


IBuffer* GpuResourceManager::createBuffer(const IBuffer::Desc& desc)
{
	auto buffer = render_device_.createBuffer(desc);
	if (!buffer) return nullptr;
	auto* result = buffer.get();
	const std::lock_guard<std::mutex> lock(buffers_mutex_);
	buffers_.push_back(std::move(buffer));
	return result;
}


ITexture* GpuResourceManager::createTexture(const ITexture::Desc& desc)
{
	auto texture = render_device_.createTexture(desc);
	if (!texture) return nullptr;
	auto* result = texture.get();
	textures_.push_back(std::move(texture));
	return result;
}


void GpuResourceManager::releaseBuffer(IBuffer& buffer)
{
	const std::lock_guard<std::mutex> lock(buffers_mutex_);
	const auto it = std::find_if(buffers_.begin(), buffers_.end(),
		[&buffer](const std::unique_ptr<IBuffer>& owned) { return owned.get() == &buffer; });
	ASSERT_MSG_RETURN_VOID(it != buffers_.end(), "Buffer is not owned by this manager");
	buffers_.erase(it);
}


void GpuResourceManager::releaseTexture(ITexture& texture)
{
	const auto it = std::find_if(textures_.begin(), textures_.end(),
		[&texture](const std::unique_ptr<ITexture>& owned) { return owned.get() == &texture; });
	ASSERT_MSG_RETURN_VOID(it != textures_.end(), "Texture is not owned by this manager");
	textures_.erase(it);
}


void GpuResourceManager::retireBuffer(IBuffer& buffer, FenceValue last_use)
{
	deferred_releases_.retire(UniqueBuffer(&buffer, GpuResourceDeleter{ this }), last_use);
}


void GpuResourceManager::retireTexture(ITexture& texture, FenceValue last_use)
{
	deferred_releases_.retire(UniqueTexture(&texture, GpuResourceDeleter{ this }), last_use);
}


GpuResourceManager::~GpuResourceManager()
{
	render_device_.waitGpuIdle();
}


GpuResourceManager::GpuResourceManager(IRenderDevice& render_device)
	: render_device_(render_device)
	, deferred_releases_(render_device)
{
}

}  // namespace render
