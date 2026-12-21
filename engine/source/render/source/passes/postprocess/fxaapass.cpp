#include "antialiasingpass.hpp"

#include "frametargetresize.hpp"
#include "interface/commandlist.h"
#include "interface/renderdevice.h"
#include "pipelinestatemanager.hpp"

#include <engine/core/utility/assert.h>
#include <engine/core/utility/profiler.h>


namespace render {

namespace {

class FxaaPass final : public IAntiAliasingPass
{
public:
	FxaaPass(IRenderDevice& render_device, IPipelineState& pipeline_state)
		: render_device_(render_device)
		, pipeline_state_(pipeline_state)
	{}

	~FxaaPass() override
	{
		if (input_)
		{
			render_device_.getResourceManager().releaseTexture(*input_);
		}
	}

	ITexture& getInput() const override { return *input_; }

	void resize(uint32_t width, uint32_t height, FrameTargetResize& targets) override
	{
		ITexture::Desc desc = {};
		desc.width = width;
		desc.height = height;
		desc.format = kBackBufferFormat;
		desc.render_target = true;
		targets.allocate(input_, desc, "FxaaInput");
	}

	void execute(ITexture& output, EResourceState output_state, uint32_t search_steps) const override
	{
		PROFILE_CPU("FXAA");
		ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, "FXAA");
		commands.transitionTexture(output, output_state, EResourceState::kRenderTarget);
		commands.setRenderTarget(output);
		commands.setPipelineState(pipeline_state_);
		commands.setFullscreenViewport(output);
		commands.setDescriptorSet(0, { DescriptorResource::textureSRV(input_) });
		commands.setGraphicsRoot32BitConstants(1, 1, &search_steps);
		commands.draw(3, 0);
		commands.transitionTexture(output, EResourceState::kRenderTarget, output_state);
		render_device_.submitCommandList(commands);
	}

private:
	IRenderDevice& render_device_;
	IPipelineState& pipeline_state_;
	ITexture* input_ = nullptr;
};

}  // namespace


template<>
std::unique_ptr<IAntiAliasingPass> IAntiAliasingPass::create<EAntiAliasingMethod::kFxaa>(
	IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager)
{
	GraphicsPipelineDesc desc = {};
	desc.shader_state.shader_name = "fxaa";
	desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 1 } });
	desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, 1);
	desc.output_merger_state.addRenderTarget(kBackBufferFormat);
	desc.output_merger_state.depth_stencil.depth_enable = false;
	desc.output_merger_state.depth_stencil.depth_write = false;
	IPipelineState* pipeline_state = pipeline_state_manager.createPipelineState(desc);
	ASSERT_MSG_RETURN_NULL(pipeline_state, "Failed to create the FXAA pipeline");
	return std::make_unique<FxaaPass>(render_device, *pipeline_state);
}

}  // namespace render
