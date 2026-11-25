#pragma once


namespace render {

class ITexture;


class LensFlarePass
{
public:
	// Detects bright sources before bloom and composites lens flare into the HDR image.
	const ITexture& execute(const ITexture& source_hdr, const ITexture& scene_color_hdr);
};

}  // namespace render
