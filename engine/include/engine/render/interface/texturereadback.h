#pragma once

#include <engine/core/utility/utility.h>

#include <cstddef>
#include <cstdint>


namespace render {

class ICommandList;
class ITexture;

class ITextureReadback : public utility::NonCopyable
{
public:
	struct Mapping
	{
		const std::byte* data = nullptr;
		uint32_t row_pitch = 0;
	};

	// Retain the buffer until the copy fence completes, then pair a successful map with unmap.
	// A single texel from a copy-source RGBA8 output into a 1x1 RGBA8 readback.
	virtual bool copyPixelFrom(ICommandList& commands, const ITexture& source, uint32_t x, uint32_t y) = 0;
	virtual Mapping map() = 0;
	virtual void unmap() = 0;

	virtual ~ITextureReadback() = default;
};

}  // namespace render
