#pragma once


namespace render {

class ITexture;


class DepthOfFieldPass
{
public:
	const ITexture& execute(const ITexture& color_hdr, const ITexture& depth);
};

}  // namespace render
