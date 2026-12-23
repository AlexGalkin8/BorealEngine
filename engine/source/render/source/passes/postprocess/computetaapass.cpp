#include "taapass.hpp"

#include "interface/commandlist.h"
#include "interface/texture.h"
#include "pipelinestatemanager.hpp"

#include <engine/core/utility/assert.h>


namespace render {

namespace {

class ComputeTaaPass final : public ITaaPass
{
public:
	ComputeTaaPass(IRenderDevice& render_device, IPipelineState& pipeline_state)
		: ITaaPass(render_device, ETaaImplementation::kCompute)
		, pipeline_state_(pipeline_state)
	{}

protected:
	void recordResolve(ICommandList& commands, ITexture& output_color, ITexture& output_depth,
		const TaaResolveInputs& inputs, const TaaConstants& constants) const override
	{
		commands.setPipelineState(pipeline_state_);
		commands.setDescriptorSet(0, {
			DescriptorResource::textureSRV(&inputs.current.color),
			DescriptorResource::textureSRV(&inputs.current.depth),
			DescriptorResource::textureSRV(&inputs.current.motion_vectors),
			DescriptorResource::textureSRV(&inputs.history_color),
			DescriptorResource::textureSRV(&inputs.history_depth),
			DescriptorResource::textureUAV(output_color), DescriptorResource::textureUAV(output_depth)
		});
		commands.setComputeRoot32BitConstants(1, sizeof(TaaConstants) / sizeof(uint32_t), &constants);
		// Match the thread group size in taa_compute.hlsl.
		constexpr uint32_t kGroupSize = 8;
		const uint32_t groups_x = (output_color.getWidth() + kGroupSize - 1) / kGroupSize;
		const uint32_t groups_y = (output_color.getHeight() + kGroupSize - 1) / kGroupSize;
		commands.dispatch(groups_x, groups_y, 1);
	}

private:
	IPipelineState& pipeline_state_;
};

}  // namespace


template<>
std::unique_ptr<ITaaPass> ITaaPass::create<ETaaImplementation::kCompute>(
	IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager)
{
	ComputePipelineDesc desc = {};
	desc.shader_state.shader_name = "postprocess/antialiasing/taa_compute";
	desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 5 }, DescriptorRange{ DescriptorType::kUAV, 0, 2 }
	});
	desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(TaaConstants) / sizeof(uint32_t));
	IPipelineState* pipeline_state = pipeline_state_manager.createPipelineState(desc);
	ASSERT_MSG_RETURN_NULL(pipeline_state, "Failed to initialize compute TAA pipeline");
	return std::make_unique<ComputeTaaPass>(render_device, *pipeline_state);
}

}  // namespace render
