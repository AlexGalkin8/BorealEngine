#include "exposurepass.hpp"


namespace render {

float ExposurePass::execute(const ITexture&) const
{
	// TODO: Meter HDR luminance and adapt to the target exposure using the frame delta time.
	return 1.0f;
}

}  // namespace render
