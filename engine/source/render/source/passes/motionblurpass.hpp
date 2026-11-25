#pragma once


namespace render {

class ITexture;


class MotionBlurPass
{
public:
	const ITexture& execute(const ITexture& color_hdr, const ITexture& depth);
};

}  // namespace render
