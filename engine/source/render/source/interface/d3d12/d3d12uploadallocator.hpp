#pragma once

#include "interface/commandlist.h"

#include <vector>


namespace render {

class D3D12Buffer;
class GpuResourceManager;


class D3D12UploadAllocator final : public utility::NonCopyable
{
public:
	explicit D3D12UploadAllocator(GpuResourceManager& resources);
	~D3D12UploadAllocator();

	UploadAllocation allocate(size_t size, size_t alignment);
	void reset();

private:
	struct Page
	{
		D3D12Buffer* buffer;
		std::byte* data;
		size_t used;
	};

	void releasePage(const Page& page);

private:
	GpuResourceManager& resources_;
	std::vector<Page> pages_;
};

}  // namespace render
