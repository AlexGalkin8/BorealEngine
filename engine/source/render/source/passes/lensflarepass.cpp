#include "lensflarepass.hpp"


namespace render {

const ITexture& LensFlarePass::execute(const ITexture&, const ITexture& scene_color_hdr)
{
	// TODO: Extract bright sources from the pre-bloom image and composite lens ghosts and a halo.
	return scene_color_hdr;
}

}  // namespace render
