#pragma once

#include "common.h"

#include <cstdint>


namespace render {

class IRenderInterface;
class ICommandList;


class ITexture : public internal::IResource
{
public:
	struct Desc
	{
		uint32_t width = 0;
		uint32_t height = 0;
		uint32_t depth = 1;
		uint32_t mipCount = 1;
		ETextureFormat format = ETextureFormat::kUnknown;
		bool render_target = false;
		bool cube = false;
		bool unordered_access = false;

		bool operator==(const Desc&) const = default;
	};

public:
	const Desc& getDesc() const { return desc_; }

	uint32_t getWidth() const { return desc_.width; }
	uint32_t getHeight() const { return desc_.height; }

	virtual ~ITexture();

	// Upload tightly packed texels or BC blocks in face-major order, with all mips per face.
	// Success means the copy completed, or was recorded for later submission on the supplied direct list.
	virtual bool uploadPixels(const void* data, uint32_t size, ICommandList* upload_commands = nullptr) = 0;

protected:
	ITexture(const Desc& desc);

	const Desc desc_;
};

}  // namespace render
