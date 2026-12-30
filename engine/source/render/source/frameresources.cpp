#include "frameresources.hpp"

#include "frametargetresize.hpp"


namespace render {

GBufferTargets FrameResources::getGBuffer() const
{
	return { *depth_texture_, *gbuffer_base_color_, *gbuffer_normal_, *gbuffer_material_, *gbuffer_motion_,
		*gbuffer_geometric_normal_, *gbuffer_emissive_, *gbuffer_specular_ };
}


void FrameResources::stageDefaults(FrameTargetResize& targets)
{
	if (!default_white_texture_)
	{
		ITexture::Desc desc = {};
		desc.width = 1;
		desc.height = 1;
		desc.format = ETextureFormat::kRGBA8_Unorm;
		targets.allocate(default_white_texture_, desc, "DefaultWhiteTexture");
		targets.allocate(default_black_texture_, desc, "DefaultBlackTexture");
		desc.cube = true;
		targets.allocate(default_black_cube_, desc, "DefaultBlackCube");
	}
}


bool FrameResources::applyResize(FrameTargetResize& targets)
{
	const bool initialize = !default_white_texture_;
	if (!targets.apply())
	{
		return false;
	}
	if (initialize)
	{
		static constexpr uint8_t kWhitePixel[4] = { 255, 255, 255, 255 };
		static constexpr uint8_t kBlackFaces[6 * 4] = {};
		if (!default_white_texture_->uploadPixels(kWhitePixel, sizeof(kWhitePixel)) ||
			!default_black_texture_->uploadPixels(kBlackFaces, sizeof(kWhitePixel)) ||
			!default_black_cube_->uploadPixels(kBlackFaces, sizeof(kBlackFaces)))
		{
			// A retry needs fresh textures, including those whose uploads already completed.
			default_white_texture_.reset();
			default_black_texture_.reset();
			default_black_cube_.reset();
			return false;
		}
	}
	return true;
}

}  // namespace render
