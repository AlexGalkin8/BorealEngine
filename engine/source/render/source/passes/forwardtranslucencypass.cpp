#include "forwardtranslucencypass.hpp"


namespace render {

void ForwardTranslucencyPass::execute(const StaticMeshDrawList&, const scene::Camera&, const ITexture&, ITexture&)
{
	// TODO: Sort translucent draws back to front and render with straight alpha blending in linear HDR.
}

}  // namespace render
