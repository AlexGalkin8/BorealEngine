#include "fxaapass.hpp"

#include "../../../../../shaders/shared/postprocess.hlsli"

#include "interface/commandlist.h"
#include "interface/renderdevice.h"
#include "pipelinestatemanager.hpp"

#include <engine/core/utility/assert.h>
#include <engine/core/utility/profiler.h>


namespace render {

std::unique_ptr<FxaaPass> FxaaPass::create(
	IPipelineStateManager& pipeline_state_manager)
{
	GraphicsPipelineDesc desc = {};
	desc.shader_state.shader_name = "postprocess/antialiasing/fxaa";
	desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 1 } });
	desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(FxaaConstants) / sizeof(uint32_t));
	desc.output_merger_state.addRenderTarget(kBackBufferFormat);
	desc.output_merger_state.depth_stencil.depth_enable = false;
	desc.output_merger_state.depth_stencil.depth_write = false;
	IPipelineState* pipeline_state = pipeline_state_manager.createPipelineState(desc);
	ASSERT_MSG_RETURN_NULL(pipeline_state, "Failed to create the FXAA pipeline");
	return std::unique_ptr<FxaaPass>(new FxaaPass(*pipeline_state));
}


FxaaPass::FxaaPass(IPipelineState& pipeline_state)
	: pipeline_state_(pipeline_state)
{}


void FxaaPass::record(ICommandList& commands, ITexture& input, ITexture& output, uint32_t search_steps) const
{
	PROFILE_CPU("FXAA");
	commands.setRenderTarget(output);
	commands.setPipelineState(pipeline_state_);
	commands.setFullscreenViewport(output);
	commands.setDescriptorSet(0, { DescriptorResource::textureSRV(&input) });
	const FxaaConstants constants{ static_cast<int>(search_steps) };
	commands.setGraphicsRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
	commands.draw(3, 0);
}

}  // namespace render
