#pragma once

#include "d3d12resource.hpp"

#include "interface/texture.h"
#include "interface/texturereadback.h"

#include <memory>


struct ID3D12Resource;


namespace render {

class D3D12RenderDevice;
class ICommandList;


class D3D12TextureReadback final : public ITextureReadback
{
public:
	static std::unique_ptr<D3D12TextureReadback> create(D3D12RenderDevice& render_device, const ITexture& texture);

	void copyFrom(ICommandList& commands, const ITexture& texture);

	bool copyPixelFrom(ICommandList& commands, const ITexture& source, uint32_t x, uint32_t y) override;
	Mapping map() override;
	void unmap() override;

	~D3D12TextureReadback() override;

private:
	D3D12TextureReadback(D3D12Resource&& buffer, const ITexture::Desc& texture_desc, uint32_t row_pitch, size_t size);

private:
	D3D12Resource buffer_;
	ITexture::Desc texture_desc_;
	uint32_t row_pitch_;
	size_t size_;
};

}  // namespace render
