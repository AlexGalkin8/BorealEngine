#pragma once

#include "interface/commandlist.h"
#include "interface/gpuresourcemanager.h"

#include <vector>


namespace render {

class D3D12UploadAllocator final : public utility::NonCopyable
{
public:
	enum class EAllocationType { kBuffer, kTexture, kTextureBatch };

	explicit D3D12UploadAllocator(GpuResourceManager& resources);

	UploadAllocation allocate(size_t size, size_t alignment, EAllocationType type = EAllocationType::kBuffer);
	void reset();
	void releasePages() { pages_.clear(); }

private:
	struct Page
	{
		Page(UniqueBuffer buffer, std::byte* data, size_t used);
		Page(Page&&) noexcept = default;
		Page& operator=(Page&& other) noexcept;
		~Page();

		UniqueBuffer buffer;
		std::byte* data;
		size_t used;
	};

	GpuResourceManager& resources_;
	std::vector<Page> pages_;
	size_t texture_page_size_;
};

}  // namespace render
