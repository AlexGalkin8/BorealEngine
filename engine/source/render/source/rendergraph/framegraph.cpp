#include "framegraph.hpp"

#include "deferredrenderformats.hpp"


namespace render {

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

}  // namespace render
