#include "postprocesspass.hpp"

#include "interface/commandlist.h"
#include "interface/renderdevice.h"
#include "pipelinestatemanager.hpp"

#include <engine/render/renderer.h>


namespace render {

namespace {

struct PostprocessConstants
{
	float exposure;
	EDebugRenderView debug_view;
};

static_assert(sizeof(PostprocessConstants) == 2 * sizeof(uint32_t));

}  // namespace


std::unique_ptr<PostprocessPass> PostprocessPass::create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager)
{
	GraphicsPipelineDesc postprocess_desc = {};
	postprocess_desc.shader_state.shader_name = "postprocess";
	postprocess_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 6 } });
	postprocess_desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(PostprocessConstants) / sizeof(uint32_t));
	postprocess_desc.output_merger_state.addRenderTarget(kBackBufferFormat);
	postprocess_desc.output_merger_state.depth_stencil.depth_enable = false;
	postprocess_desc.output_merger_state.depth_stencil.depth_write = false;
	IPipelineState& pipeline_state = pipeline_state_manager.createPipelineState(postprocess_desc);

	return std::unique_ptr<PostprocessPass>(new PostprocessPass(render_device, pipeline_state));
}


void PostprocessPass::execute(const PostprocessInputs& inputs, ITexture& output, EDebugRenderView debug_view) const
{
	constexpr float kExposure = 1.0f;
	const PostprocessConstants constants = { kExposure, debug_view };
	const bool show_shadow_map = debug_view == EDebugRenderView::kShadowMap;
	ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, "Postprocess");
	if (show_shadow_map)
	{
		commands.transitionTexture(inputs.shadow_debug_source, EResourceState::kDepthWrite, EResourceState::kShaderResource);
	}
	commands.transitionTexture(output, EResourceState::kPresent, EResourceState::kRenderTarget);
	commands.setRenderTarget(output);
	commands.setPipelineState(pipeline_state_);
	commands.setFullscreenViewport(output);
	commands.setDescriptorSet(0, { DescriptorResource::textureSRV(&inputs.lighting_hdr),
		DescriptorResource::textureSRV(&inputs.albedo), DescriptorResource::textureSRV(&inputs.world_normal),
		DescriptorResource::textureSRV(&inputs.material), DescriptorResource::textureSRV(&inputs.ambient_occlusion),
		DescriptorResource::textureSRV(&inputs.shadow_debug_source) });
	commands.setGraphicsRoot32BitConstants(1, sizeof(PostprocessConstants) / sizeof(uint32_t), &constants);
	commands.draw(3, 0);
	commands.transitionTexture(output, EResourceState::kRenderTarget, EResourceState::kPresent);
	if (show_shadow_map)
	{
		commands.transitionTexture(inputs.shadow_debug_source, EResourceState::kShaderResource, EResourceState::kDepthWrite);
	}
	render_device_.submitCommandList(commands);
}


PostprocessPass::PostprocessPass(IRenderDevice& render_device, IPipelineState& pipeline_state)
	: render_device_(render_device)
	, pipeline_state_(pipeline_state)
{}


}  // namespace render
