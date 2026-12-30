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


UniqueBuffer GpuResourceManager::createUniqueBuffer(const IBuffer::Desc& desc, [[maybe_unused]] EGpuMemoryGroup group)
{
	auto buffer = render_device_.createBuffer(desc);
	if (!buffer) return nullptr;
	auto* result = buffer.get();
	const std::lock_guard lock(resources_mutex_);
	buffers_.push_back(std::move(buffer));
#ifndef BOREAL_DEPLOY
	trackAllocation(*result, group);
#endif
	return { result, GpuResourceDeleter{ this } };
}


UniqueTexture GpuResourceManager::createUniqueTexture(const ITexture::Desc& desc, [[maybe_unused]] EGpuMemoryGroup group)
{
	auto texture = render_device_.createTexture(desc);
	if (!texture) return nullptr;
	auto* result = texture.get();
	const std::lock_guard lock(resources_mutex_);
	textures_.push_back(std::move(texture));
#ifndef BOREAL_DEPLOY
	trackAllocation(*result, group);
#endif
	return { result, GpuResourceDeleter{ this } };
}


#ifndef BOREAL_DEPLOY
void GpuResourceManager::trackAllocation(internal::IResource& resource, EGpuMemoryGroup group)
{
	if (!resource.default_heap_bytes_) return;

	resource.memory_group_ = group;
	resource.allocation_serial_ = ++allocation_serial_;
	live_bytes_ += resource.default_heap_bytes_;
	const size_t index = static_cast<size_t>(group);
	live_groups_[index] += resource.default_heap_bytes_;
	peak_.group_peaks[index] = std::max(peak_.group_peaks[index], live_groups_[index]);
	if (live_bytes_ > peak_.bytes)
	{
		capturePeak();
	}
}


void GpuResourceManager::capturePeak()
{
	peak_.bytes = live_bytes_;
	peak_.last_submission = deferred_releases_.lastSubmission();
	peak_serial_ = allocation_serial_;
	peak_.entries.clear();
}


void GpuResourceManager::trackRelease(const internal::IResource& resource, const ITexture::Desc* desc)
{
	if (!resource.default_heap_bytes_) return;

	live_bytes_ -= resource.default_heap_bytes_;
	live_groups_[static_cast<size_t>(resource.memory_group_)] -= resource.default_heap_bytes_;
	// Keep only metadata for peak members that have since died. No registry scan on allocation.
	if (resource.allocation_serial_ <= peak_serial_)
	{
		peak_.entries.push_back(describe(resource, desc));
	}
}


GpuMemoryEntry GpuResourceManager::describe(const internal::IResource& resource, const ITexture::Desc* desc)
{
	const std::lock_guard lock(resource.name_mutex_);
	GpuMemoryEntry entry{ resource.memory_group_, resource.getID(), resource.default_heap_bytes_, resource.getName() };
	if (entry.name.empty()) entry.name = "Resource #" + std::to_string(resource.getID());
	entry.retirement_fence = resource.retirement_fence_.load();
	if (desc)
	{
		entry.width = desc->width;
		entry.height = desc->height;
		entry.mip_count = desc->mipCount;
	}
	return entry;
}


void GpuResourceManager::appendResources(std::vector<GpuMemoryEntry>& entries, uint64_t serial) const
{
	entries.reserve(entries.size() + buffers_.size() + textures_.size());
	for (const auto& buffer : buffers_)
	{
		if (buffer->default_heap_bytes_ && buffer->allocation_serial_ <= serial)
		{
			entries.push_back(describe(*buffer, nullptr));
		}
	}
	for (const auto& texture : textures_)
	{
		if (texture->default_heap_bytes_ && texture->allocation_serial_ <= serial)
		{
			entries.push_back(describe(*texture, &texture->getDesc()));
		}
	}
}


std::vector<GpuMemoryEntry> GpuResourceManager::getGpuMemoryBreakdown() const
{
	const std::lock_guard lock(resources_mutex_);
	std::vector<GpuMemoryEntry> entries;
	appendResources(entries, allocation_serial_);
	return entries;
}


GpuMemoryPeak GpuResourceManager::getGpuMemoryPeak() const
{
	const std::lock_guard lock(resources_mutex_);
	auto snapshot = peak_;
	appendResources(snapshot.entries, peak_serial_);
	return snapshot;
}


void GpuResourceManager::resetGpuMemoryPeaks()
{
	const std::lock_guard lock(resources_mutex_);
	peak_.group_peaks = live_groups_;
	capturePeak();
}
#endif


void GpuResourceManager::releaseBuffer(IBuffer& buffer)
{
	const std::lock_guard<std::mutex> lock(resources_mutex_);
	const auto it = std::find_if(buffers_.begin(), buffers_.end(),
		[&buffer](const std::unique_ptr<IBuffer>& owned) { return owned.get() == &buffer; });
	ASSERT_MSG_RETURN_VOID(it != buffers_.end(), "Buffer is not owned by this manager");
#ifndef BOREAL_DEPLOY
	trackRelease(buffer, nullptr);
#endif
	buffers_.erase(it);
}


void GpuResourceManager::releaseTexture(ITexture& texture)
{
	const std::lock_guard lock(resources_mutex_);
	const auto it = std::find_if(textures_.begin(), textures_.end(),
		[&texture](const std::unique_ptr<ITexture>& owned) { return owned.get() == &texture; });
	ASSERT_MSG_RETURN_VOID(it != textures_.end(), "Texture is not owned by this manager");
#ifndef BOREAL_DEPLOY
	trackRelease(texture, &texture.getDesc());
#endif
	textures_.erase(it);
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
