#include "motionblurpass.hpp"


namespace render {

const ITexture& MotionBlurPass::execute(const ITexture& color_hdr, const ITexture&)
{
	// TODO: Add motion vectors before accumulating depth-aware samples along each pixel's velocity.
	return color_hdr;
}

}  // namespace render
