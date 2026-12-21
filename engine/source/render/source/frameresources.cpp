#include "frameresources.hpp"

#include "deferredrenderformats.hpp"
#include "frametargetresize.hpp"


namespace render {

FrameResources::~FrameResources()
{
	for (ITexture* texture : { depth_texture_, gbuffer_base_color_, gbuffer_normal_, gbuffer_material_, gbuffer_motion_,
		gbuffer_geometric_normal_, gbuffer_emissive_, gbuffer_specular_, scene_lighting_hdr_, default_white_texture_,
		default_black_texture_, default_black_cube_ })
	{
		if (texture)
		{
			resources_.releaseTexture(*texture);
		}
	}
}


GBufferTargets FrameResources::getGBuffer() const
{
	return { *depth_texture_, *gbuffer_base_color_, *gbuffer_normal_, *gbuffer_material_, *gbuffer_motion_,
		*gbuffer_geometric_normal_, *gbuffer_emissive_, *gbuffer_specular_ };
}


void FrameResources::stageResize(uint32_t width, uint32_t height, FrameTargetResize& targets)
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

	ITexture::Desc desc = {};
	desc.width = width;
	desc.height = height;
	desc.format = kSceneDepthFormat;
	targets.allocate(depth_texture_, desc, "DepthPrepassDepth");

	desc.render_target = true;
	desc.format = kGBufferBaseColorFormat;
	targets.allocate(gbuffer_base_color_, desc, "GBufferAlbedo");
	desc.format = kGBufferNormalFormat;
	targets.allocate(gbuffer_normal_, desc, "GBufferWorldNormal");
	desc.format = kGBufferMaterialFormat;
	targets.allocate(gbuffer_material_, desc, "GBufferMaterial");
	desc.format = kGBufferMotionFormat;
	targets.allocate(gbuffer_motion_, desc, "GBufferMotion");
	desc.format = kGBufferGeometricNormalFormat;
	targets.allocate(gbuffer_geometric_normal_, desc, "GBufferGeometricNormal");
	desc.format = kGBufferEmissiveFormat;
	targets.allocate(gbuffer_emissive_, desc, "GBufferEmissive");
	desc.format = kGBufferSpecularFormat;
	targets.allocate(gbuffer_specular_, desc, "GBufferSpecular");
	desc.format = kSceneLightingFormat;
	targets.allocate(scene_lighting_hdr_, desc, "SceneLightingHDR");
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
		default_white_texture_->uploadPixels(kWhitePixel, sizeof(kWhitePixel));
		default_black_texture_->uploadPixels(kBlackFaces, sizeof(kWhitePixel));
		default_black_cube_->uploadPixels(kBlackFaces, sizeof(kBlackFaces));
	}
	return true;
}

}  // namespace render
