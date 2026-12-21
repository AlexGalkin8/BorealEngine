#include "tonemappingpass.hpp"

#include "postprocessinputs.hpp"
#include "interface/commandlist.h"
#include "interface/renderdevice.h"
#include "interface/texture.h"
#include "pipelinestatemanager.hpp"

#include <engine/core/utility/assert.h>
#include <engine/render/debug/gpuprofiler.h>


namespace render {

namespace {

struct ToneMappingConstants
{
	float exposure;
	EDebugRenderView debug_view;
	ETaaDebugView taa_debug_view;
	uint32_t auto_exposure_enabled;
};

static_assert(sizeof(ToneMappingConstants) == 4 * sizeof(uint32_t));

}  // namespace


std::unique_ptr<ToneMappingPass> ToneMappingPass::create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager)
{
	GraphicsPipelineDesc desc = {};
	desc.shader_state.shader_name = "postprocess";
	desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 9 } });
	desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(ToneMappingConstants) / sizeof(uint32_t));
	desc.output_merger_state.addRenderTarget(kBackBufferFormat);
	desc.output_merger_state.depth_stencil.depth_enable = false;
	desc.output_merger_state.depth_stencil.depth_write = false;
	IPipelineState* pipeline_state = pipeline_state_manager.createPipelineState(desc);
	ASSERT_MSG_RETURN_NULL(pipeline_state, "Failed to create the tone mapping pipeline");
	return std::unique_ptr<ToneMappingPass>(new ToneMappingPass(render_device, *pipeline_state));
}


ToneMappingPass::ToneMappingPass(IRenderDevice& render_device, IPipelineState& pipeline_state)
	: render_device_(render_device)
	, pipeline_state_(pipeline_state)
{}


void ToneMappingPass::execute(const PostprocessInputs& inputs, const ITexture& color_hdr, ITexture& output,
	EResourceState output_state, const ToneMappingParams& params) const
{
	const ToneMappingConstants constants{ params.exposure, params.debug_view, params.taa_debug_view, params.auto_exposure != nullptr };
	const bool show_shadow_map = params.debug_view == EDebugRenderView::kShadowMap &&
		isDepthTextureFormat(inputs.shadow_debug_source.getDesc().format);
	const char* command_name = params.resolve_only ? "Resolve output" : "Postprocess";
	ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, command_name);
	if (show_shadow_map)
	{
		commands.transitionTexture(inputs.shadow_debug_source, EResourceState::kDepthWrite, EResourceState::kShaderResource);
	}
	commands.transitionTexture(output, output_state, EResourceState::kRenderTarget);
	commands.setRenderTarget(output);
	commands.setPipelineState(pipeline_state_);
	commands.setFullscreenViewport(output);
	commands.setDescriptorSet(0, { DescriptorResource::textureSRV(&color_hdr),
		DescriptorResource::textureSRV(&inputs.albedo), DescriptorResource::textureSRV(&inputs.world_normal),
		DescriptorResource::textureSRV(&inputs.material), DescriptorResource::textureSRV(&inputs.ambient_occlusion),
		DescriptorResource::textureSRV(&inputs.shadow_debug_source), DescriptorResource::textureSRV(&inputs.motion_vectors),
		DescriptorResource::textureSRV(params.auto_exposure ? params.auto_exposure : &color_hdr),
		DescriptorResource::textureSRV(&inputs.reflection_hits) });
	commands.setGraphicsRoot32BitConstants(1, sizeof(ToneMappingConstants) / sizeof(uint32_t), &constants);
	if (params.debug_view == EDebugRenderView::kFinal && params.taa_debug_view == ETaaDebugView::kOff)
	{
		PROFILE_GPU(commands, "Tone mapping");
		commands.draw(3, 0);
	}
	else
	{
		commands.draw(3, 0);
	}
	commands.transitionTexture(output, EResourceState::kRenderTarget, output_state);
	if (show_shadow_map)
	{
		commands.transitionTexture(inputs.shadow_debug_source, EResourceState::kShaderResource, EResourceState::kDepthWrite);
	}
	render_device_.submitCommandList(commands);
}

}  // namespace render
