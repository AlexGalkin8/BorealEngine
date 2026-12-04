#pragma once

#include <engine/core/utility/utility.h>

#include <cstddef>
#include <cstdint>


namespace render {

class ITextureReadback : public utility::NonCopyable
{
public:
	struct Mapping
	{
		const std::byte* data = nullptr;
		uint32_t row_pitch = 0;
	};

	// Retain the buffer until the copy fence completes, then pair a successful map with unmap.
	virtual Mapping map() = 0;
	virtual void unmap() = 0;

	virtual ~ITextureReadback() = default;
};

}  // namespace render
