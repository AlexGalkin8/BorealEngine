#include "rendergraph/framegraph.hpp"
#include "frameresources.hpp"

#include "deferredrenderformats.hpp"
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


FrameGraph::FrameGraph(FrameResources& resources, ITexture& target, uint32_t width, uint32_t height)
{
	ITexture::Desc desc = {};
	desc.width = width;
	desc.height = height;
	desc.format = kSceneDepthFormat;
	depth = graph.createAttachment("DepthPrepassDepth", desc, resources.depth_texture_);

	desc.render_target = true;
	desc.format = kGBufferBaseColorFormat;
	colors[0] = graph.createAttachment("GBufferAlbedo", desc, resources.gbuffer_base_color_);
	desc.format = kGBufferNormalFormat;
	colors[1] = graph.createAttachment("GBufferWorldNormal", desc, resources.gbuffer_normal_);
	desc.format = kGBufferMaterialFormat;
	colors[2] = graph.createAttachment("GBufferMaterial", desc, resources.gbuffer_material_);
	desc.format = kGBufferMotionFormat;
	colors[3] = graph.createAttachment("GBufferMotion", desc, resources.gbuffer_motion_);
	desc.format = kGBufferGeometricNormalFormat;
	colors[4] = graph.createAttachment("GBufferGeometricNormal", desc, resources.gbuffer_geometric_normal_);
	desc.format = kGBufferEmissiveFormat;
	colors[5] = graph.createAttachment("GBufferEmissive", desc, resources.gbuffer_emissive_);
	desc.format = kGBufferSpecularFormat;
	colors[6] = graph.createAttachment("GBufferSpecular", desc, resources.gbuffer_specular_);
	desc.format = kSceneLightingFormat;
	hdr = graph.createAttachment("SceneLightingHDR", desc, resources.scene_lighting_hdr_);
	output = graph.importTexture("Output", target);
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
