#include "depthoffieldpass.hpp"


namespace render {

const ITexture& DepthOfFieldPass::execute(const ITexture& color_hdr, const ITexture&)
{
	// TODO: Compute the circle of confusion from depth and focus settings before blurring near and far samples.
	return color_hdr;
}

}  // namespace render
