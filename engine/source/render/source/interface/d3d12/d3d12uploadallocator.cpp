#include "d3d12uploadallocator.hpp"

#include "d3d12buffer.hpp"
#include "d3d12common.hpp"

#include <engine/core/utility/profiler.h>

#include <algorithm>
#include <bit>
#include <utility>


namespace render {

namespace {

constexpr size_t kPageSize = 256 * 1024;
constexpr size_t kInitialTexturePageSize = 4 * 1024 * 1024;
constexpr size_t kMaxTexturePageSize = 128 * 1024 * 1024;
constexpr size_t kRawElementSize = sizeof(uint32_t);
constexpr size_t kMaxPageSize = size_t{ UINT32_MAX } * kRawElementSize;

}  // namespace


D3D12UploadAllocator::D3D12UploadAllocator(GpuResourceManager& resources)
	: resources_(resources)
	, texture_page_size_(kInitialTexturePageSize)
{}


D3D12UploadAllocator::Page::Page(UniqueBuffer buffer, std::byte* data, size_t used)
	: buffer(std::move(buffer))
	, data(data)
	, used(used)
{}


D3D12UploadAllocator::Page& D3D12UploadAllocator::Page::operator=(Page&& other) noexcept
{
	// Keep each mapping paired with its buffer when erase_if compacts the page list.
	buffer.swap(other.buffer);
	std::swap(data, other.data);
	std::swap(used, other.used);
	return *this;
}


D3D12UploadAllocator::Page::~Page()
{
	if (buffer)
	{
		static_cast<D3D12Buffer&>(*buffer).getResource()->Unmap(0, nullptr);
	}
}


UploadAllocation D3D12UploadAllocator::allocate(size_t size, size_t alignment, EAllocationType type)
{
	if (size == 0)
	{
		return {};
	}
	ASSERT_MSG_RETURN_EMPTY(std::has_single_bit(alignment) && size <= kMaxPageSize, "Invalid upload allocation size or alignment");

	const bool texture_upload = type != EAllocationType::kBuffer;
	for (Page& page : pages_)
	{
		if (!texture_upload && page.buffer->getDesc().usage == EBufferUsage::kCopyUpload)
		{
			continue;
		}
		const size_t remaining = page.buffer->getDesc().size - page.used;
		const size_t mask = alignment - 1;
		const size_t padding = (alignment - (page.used & mask)) & mask;
		if (padding <= remaining && size <= remaining - padding)
		{
			const size_t offset = page.used + padding;
			page.used = offset + size;
			return { page.buffer.get(), page.data + offset, offset, size };
		}
	}

	PROFILE_CPU("Create upload page");
	const bool texture_batch = type == EAllocationType::kTextureBatch;
	const size_t minimum_size = std::max(kPageSize, (size + kRawElementSize - 1) & ~(kRawElementSize - 1));
	size_t page_size = texture_batch ? std::max(texture_page_size_, minimum_size) : minimum_size;
	const EBufferUsage usage = texture_upload ? EBufferUsage::kCopyUpload : (EBufferUsage::kRaw | EBufferUsage::kCpuWrite);
	auto buffer = resources_.createUniqueBuffer({ page_size, 0, 0, usage });
	if (!buffer && page_size > minimum_size)
	{
		page_size = minimum_size;
		buffer = resources_.createUniqueBuffer({ page_size, 0, 0, usage });
	}
	if (!buffer)
	{
		return {};
	}

	auto* page_buffer = static_cast<D3D12Buffer*>(buffer.get());
	void* mapped = nullptr;
	const D3D12_RANGE read_range{ 0, 0 };
	D3D12_ASSERT_RETURN(page_buffer->getResource()->Map(0, &read_range, &mapped), UploadAllocation{});

	SET_RENDER_OBJECT_DEBUG_NAME(*buffer, "CommandList Upload Page");
	std::byte* data = static_cast<std::byte*>(mapped);
	pages_.push_back(Page(std::move(buffer), data, size));
	if (texture_batch)
	{
		// Grow pages within the batch so subsequent textures share the same upload resources.
		texture_page_size_ = 2 * std::min(page_size, kMaxTexturePageSize / 2);
	}
	return { page_buffer, data, 0, size };
}


void D3D12UploadAllocator::reset()
{
	texture_page_size_ = kInitialTexturePageSize;
	// Large resource uploads can be infrequent. Keep only regular pages in the command list pool.
	std::erase_if(pages_, [](const Page& page) { return page.buffer->getDesc().size > kPageSize; });
	for (Page& page : pages_)
	{
		page.used = 0;
	}
}

}  // namespace render
