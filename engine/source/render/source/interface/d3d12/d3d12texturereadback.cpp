#include "d3d12texturereadback.hpp"

#include "d3d12commandlist.hpp"
#include "d3d12common.hpp"
#include "d3d12renderdevice.hpp"
#include "d3d12texture.hpp"

#include <limits>


namespace render {

std::unique_ptr<D3D12TextureReadback> D3D12TextureReadback::create(D3D12RenderDevice& render_device, const ITexture& texture)
{
	const ITexture::Desc& texture_desc = texture.getDesc();
	ASSERT_MSG_RETURN_NULL(texture_desc.depth == 1 && !texture_desc.cube && !isDepthTextureFormat(texture_desc.format),
		"Texture readback requires a 2D color texture");

	const D3D12_RESOURCE_DESC source_desc = static_cast<const D3D12Texture&>(texture).getResource()->GetDesc();
	ASSERT_MSG_RETURN_NULL(source_desc.SampleDesc.Count == 1, "Multisampled textures must be resolved before readback");
	ID3D12Device9& device = *render_device.getD3D12Device();
	D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout = {};
	uint64_t size = 0;
	device.GetCopyableFootprints(&source_desc, 0, 1, 0, &layout, nullptr, nullptr, &size);
	ASSERT_MSG_RETURN_NULL(size > 0 && size < (std::numeric_limits<size_t>::max)(), "Texture readback footprint is invalid");

	D3D12_RESOURCE_DESC buffer_desc = {};
	buffer_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	buffer_desc.Width = size;
	buffer_desc.Height = 1;
	buffer_desc.DepthOrArraySize = 1;
	buffer_desc.MipLevels = 1;
	buffer_desc.SampleDesc.Count = 1;
	buffer_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	D3D12Resource buffer;
	D3D12_ASSERT_RETURN_NULL(render_device.allocateResource(buffer, D3D12_HEAP_TYPE_READBACK, buffer_desc, D3D12_RESOURCE_STATE_COPY_DEST));
	return std::unique_ptr<D3D12TextureReadback>(new D3D12TextureReadback(std::move(buffer), texture_desc, layout.Footprint.RowPitch, size));
}


void D3D12TextureReadback::copyFrom(ICommandList& commands, const ITexture& texture)
{
	const ITexture::Desc& desc = texture.getDesc();
	ASSERT_MSG_RETURN_VOID(desc.width == texture_desc_.width && desc.height == texture_desc_.height && desc.format == texture_desc_.format &&
		!desc.cube && desc.depth == 1, "Readback source does not match the allocated footprint");

	D3D12_TEXTURE_COPY_LOCATION source = {};
	source.pResource = static_cast<const D3D12Texture&>(texture).getResource();
	source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	D3D12_TEXTURE_COPY_LOCATION destination = {};
	destination.pResource = buffer_.get();
	destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
	const DXGI_FORMAT format = internal::translateTextureFormatToDxgiFormat(desc.format);
	destination.PlacedFootprint.Footprint = { format, desc.width, desc.height, 1, row_pitch_ };
	static_cast<D3D12CommandList&>(commands).getD3D12CommandList()->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
}


bool D3D12TextureReadback::copyPixelFrom(ICommandList& commands, const ITexture& texture, uint32_t x, uint32_t y)
{
	const auto& desc = texture.getDesc();
	if (texture_desc_.width != 1 || texture_desc_.height != 1 || desc.format != ETextureFormat::kRGBA8_Unorm ||
		desc.format != texture_desc_.format || desc.cube || desc.depth != 1 || x >= desc.width || y >= desc.height) return false;

	D3D12_TEXTURE_COPY_LOCATION source = {};
	source.pResource = static_cast<const D3D12Texture&>(texture).getResource();
	source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	D3D12_TEXTURE_COPY_LOCATION destination = {};
	destination.pResource = buffer_.get();
	destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
	destination.PlacedFootprint.Footprint = { DXGI_FORMAT_R8G8B8A8_UNORM, 1, 1, 1, row_pitch_ };
	const D3D12_BOX box{ x, y, 0, x + 1, y + 1, 1 };
	static_cast<D3D12CommandList&>(commands).getD3D12CommandList()->CopyTextureRegion(&destination, 0, 0, 0, &source, &box);
	return true;
}


ITextureReadback::Mapping D3D12TextureReadback::map()
{
	const D3D12_RANGE read_range = { 0, size_ };
	void* mapped = nullptr;
	D3D12_ASSERT_RETURN(buffer_->Map(0, &read_range, &mapped), Mapping{});
	return { static_cast<const std::byte*>(mapped), row_pitch_ };
}


void D3D12TextureReadback::unmap()
{
	const D3D12_RANGE written_range = {};
	buffer_->Unmap(0, &written_range);
}


D3D12TextureReadback::~D3D12TextureReadback() = default;


D3D12TextureReadback::D3D12TextureReadback(D3D12Resource&& buffer, const ITexture::Desc& texture_desc, uint32_t row_pitch, size_t size)
	: buffer_(std::move(buffer))
	, texture_desc_(texture_desc)
	, row_pitch_(row_pitch)
	, size_(size)
{}

}  // namespace render
