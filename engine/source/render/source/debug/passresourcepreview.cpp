#include "passresourcepreview.hpp"

#include "interface/commandlist.h"
#include "interface/renderdevice.h"
#include "interface/texture.h"
#include "pipelinestatemanager.hpp"

#include <engine/render/renderer.h>


namespace render {

namespace {

struct PassPreviewConstants
{
	math::Vector2 inverse_output_size;
	math::Vector2 depth_range;
	uint32_t mode;
};

static_assert(sizeof(PassPreviewConstants) == 5 * sizeof(uint32_t));

}  // namespace


std::unique_ptr<PassResourcePreview> PassResourcePreview::create(IRenderDevice& device, IPipelineStateManager& pipelines)
{
	GraphicsPipelineDesc preview_desc{};
	preview_desc.output_merger_state.addRenderTarget(kBackBufferFormat);
	preview_desc.output_merger_state.depth_stencil.depth_enable = false;
	preview_desc.output_merger_state.depth_stencil.depth_write = false;
	preview_desc.shader_state.shader_name = "pass_resource_preview";
	preview_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 1 } });
	preview_desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(PassPreviewConstants) / sizeof(uint32_t));
	auto* preview_2d = pipelines.createPipelineState(preview_desc);
	preview_desc.shader_state.addDefine(L"CUBE_PREVIEW", L"1");
	auto* preview_cube = pipelines.createPipelineState(preview_desc);
	if (!preview_2d || !preview_cube)
	{
		return nullptr;
	}
	return std::unique_ptr<PassResourcePreview>(new PassResourcePreview(device, *preview_2d, *preview_cube));
}


PassResourcePreview::PassResourcePreview(IRenderDevice& device, IPipelineState& preview_2d, IPipelineState& preview_cube)
	: render_device_(device)
	, preview_2d_(preview_2d)
	, preview_cube_(preview_cube)
{}


void PassResourcePreview::draw(const ITexture& texture, ITexture& output, ERenderOutput render_output, Mode mode,
	math::Vector2 depth_range, ITexture* depth_write_source) const
{
	if (&texture == &output)
	{
		return;
	}

	const EResourceState output_state = render_output == ERenderOutput::kBackBuffer ? EResourceState::kPresent : EResourceState::kShaderResource;
	ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, "Pass resource preview");
	if (depth_write_source)
	{
		commands.transitionTexture(*depth_write_source, EResourceState::kDepthWrite, EResourceState::kShaderResource);
	}
	commands.transitionTexture(output, output_state, EResourceState::kRenderTarget);
	commands.setRenderTarget(output);
	commands.setFullscreenViewport(output);
	commands.setPipelineState(texture.getDesc().cube ? preview_cube_ : preview_2d_);
	commands.setDescriptorSet(0, { DescriptorResource::textureSRV(&texture) });
	const PassPreviewConstants constants = {
		{ 1.0f / static_cast<float>(output.getWidth()), 1.0f / static_cast<float>(output.getHeight()) },
		depth_range, static_cast<uint32_t>(mode)
	};
	commands.setGraphicsRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
	commands.draw(3, 0);
	commands.transitionTexture(output, EResourceState::kRenderTarget, output_state);
	if (depth_write_source)
	{
		commands.transitionTexture(*depth_write_source, EResourceState::kShaderResource, EResourceState::kDepthWrite);
	}
	render_device_.submitCommandList(commands);
}

}  // namespace render
