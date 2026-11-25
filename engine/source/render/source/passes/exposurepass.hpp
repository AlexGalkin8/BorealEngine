#pragma once


namespace render {

class ITexture;


class ExposurePass
{
public:
	// Returns the exposure multiplier used by tone mapping.
	float execute(const ITexture& scene_color_hdr) const;
};

}  // namespace render
