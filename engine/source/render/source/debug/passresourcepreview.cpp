#include <engine/core/utility/assert.h>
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
	PassResourcePreview::Mode mode;
};

static_assert(sizeof(PassPreviewConstants) == 5 * sizeof(uint32_t));

}  // namespace


std::unique_ptr<PassResourcePreview> PassResourcePreview::create(IRenderDevice& device, IPipelineStateManager& pipelines)
{
	GraphicsPipelineDesc preview_desc{};
	preview_desc.output_merger_state.addRenderTarget(kBackBufferFormat);
	preview_desc.output_merger_state.depth_stencil.depth_enable = false;
	preview_desc.output_merger_state.depth_stencil.depth_write = false;
	preview_desc.shader_state.shader_name = "debug/pass_resource_preview";
	preview_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 2 } });
	preview_desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(PassPreviewConstants) / sizeof(uint32_t));
	auto* preview_2d = pipelines.createPipelineState(preview_desc);
	preview_desc.shader_state.addDefine(L"CUBE_PREVIEW", L"1");
	preview_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 1 } });
	auto* preview_cube = pipelines.createPipelineState(preview_desc);
	if (!preview_2d || !preview_cube)
	{
		return nullptr;
	}
	auto result = std::unique_ptr<PassResourcePreview>(new PassResourcePreview(device, *preview_2d, *preview_cube));
	preview_desc.output_merger_state.render_targets[0].format = ETextureFormat::kRGBA32_Float;
	result->pixel_cube_ = pipelines.createPipelineState(preview_desc);
	preview_desc.shader_state = {};
	preview_desc.shader_state.shader_name = "debug/pass_resource_preview";
	preview_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 2 } });
	result->pixel_2d_ = pipelines.createPipelineState(preview_desc);
	if (!result->pixel_2d_ || !result->pixel_cube_) return nullptr;
	return result;
}


PassResourcePreview::PassResourcePreview(IRenderDevice& device, IPipelineState& preview_2d, IPipelineState& preview_cube)
	: render_device_(device)
	, preview_2d_(preview_2d)
	, preview_cube_(preview_cube)
{}


void PassResourcePreview::draw(ICommandList& commands, const ITexture& texture, ITexture& output, Mode mode,
	math::Vector2 depth_range, const ITexture* base_color) const
{
	if (&texture == &output)
	{
		return;
	}

	commands.setRenderTarget(output);
	commands.setFullscreenViewport(output);
	const bool cube = texture.getDesc().cube;
	if (mode == Mode::kPixel) commands.setPipelineState(cube ? *pixel_cube_ : *pixel_2d_);
	else commands.setPipelineState(cube ? preview_cube_ : preview_2d_);
	const auto source = DescriptorResource::textureSRV(&texture);
	if (cube) commands.setDescriptorSet(0, { source });
	else commands.setDescriptorSet(0, { source, base_color ? DescriptorResource::textureSRV(base_color) : source });
	const PassPreviewConstants constants = {
		{ 1.0f / static_cast<float>(output.getWidth()), 1.0f / static_cast<float>(output.getHeight()) },
		depth_range, mode
	};
	commands.setGraphicsRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
	commands.draw(3, 0);
}

}  // namespace render
