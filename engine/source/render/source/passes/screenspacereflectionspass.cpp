#include "screenspacereflectionspass.hpp"


namespace render {

ITexture& ScreenSpaceReflectionsPass::execute(const scene::Camera&, const ScreenSpaceReflectionsInputs& inputs)
{
	// TODO: Trace the opaque depth buffer and resolve hits with a confidence weight for composition with specular IBL.
	return inputs.scene_color_hdr;
}

}  // namespace render
