#include "taapass.hpp"

#include "deferredrenderformats.hpp"
#include "interface/commandlist.h"
#include "pipelinestatemanager.hpp"

#include <engine/core/utility/assert.h>


namespace render {

namespace {

class RasterTaaPass final : public ITaaPass
{
public:
	RasterTaaPass(IRenderDevice& render_device, IPipelineState& pipeline_state)
		: ITaaPass(render_device, ETaaImplementation::kRaster)
		, pipeline_state_(pipeline_state)
	{}

protected:
	void recordResolve(ICommandList& commands, ITexture& output_color, ITexture& output_depth,
		const TaaResolveInputs& inputs, const TaaConstants& constants) const override
	{
		commands.setRenderTargets({ &output_color, &output_depth });
		commands.setPipelineState(pipeline_state_);
		commands.setFullscreenViewport(output_color);
		commands.setDescriptorSet(0, {
			DescriptorResource::textureSRV(&inputs.current.color),
			DescriptorResource::textureSRV(&inputs.current.depth),
			DescriptorResource::textureSRV(&inputs.current.motion_vectors),
			DescriptorResource::textureSRV(&inputs.history_color),
			DescriptorResource::textureSRV(&inputs.history_depth)
		});
		commands.setGraphicsRoot32BitConstants(1, sizeof(TaaConstants) / sizeof(uint32_t), &constants);
		commands.draw(3, 0);
	}

private:
	IPipelineState& pipeline_state_;
};

}  // namespace


template<>
std::unique_ptr<ITaaPass> ITaaPass::create<ETaaImplementation::kRaster>(
	IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager)
{
	GraphicsPipelineDesc desc = {};
	desc.shader_state.shader_name = "postprocess/antialiasing/taa_raster";
	desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 5 } });
	desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(TaaConstants) / sizeof(uint32_t));
	desc.output_merger_state.addRenderTarget(kSceneLightingFormat);
	desc.output_merger_state.addRenderTarget(kTaaHistoryDepthFormat);
	desc.output_merger_state.depth_stencil.depth_enable = false;
	desc.output_merger_state.depth_stencil.depth_write = false;
	IPipelineState* pipeline_state = pipeline_state_manager.createPipelineState(desc);
	ASSERT_MSG_RETURN_NULL(pipeline_state, "Failed to create the raster TAA pipeline");
	return std::make_unique<RasterTaaPass>(render_device, *pipeline_state);
}

}  // namespace render
