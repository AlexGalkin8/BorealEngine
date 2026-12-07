#include "screenspaceglobalilluminationpass.hpp"

#include "deferredrenderformats.hpp"
#include "frametargetresize.hpp"
#include "interface/commandlist.h"
#include "interface/renderdevice.h"
#include "pipelinestatemanager.hpp"

#include <engine/core/utility/assert.h>
#include <engine/core/utility/profiler.h>
#include <engine/render/renderer.h>
#include <engine/scene/camera.h>

#include <algorithm>


namespace render {

namespace {

struct GlobalIlluminationConstants
{
	math::Matrix4x4 inverse_view_projection;
	math::Matrix4x4 view_projection;
	float near_plane;
	float far_plane;
	EScreenSpaceNoisePattern noise_pattern;
	uint32_t ray_count;
};

static_assert(sizeof(GlobalIlluminationConstants) == 36 * sizeof(uint32_t));

constexpr uint32_t kFilterConstantCount = 16;
static_assert(sizeof(math::Matrix4x4) == kFilterConstantCount * sizeof(uint32_t));

}  // namespace


std::unique_ptr<ScreenSpaceGlobalIlluminationPass> ScreenSpaceGlobalIlluminationPass::create(
	IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager)
{
	GraphicsPipelineDesc desc = {};
	desc.shader_state.shader_name = "screen_space_global_illumination";
	desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 8 } });
	desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(GlobalIlluminationConstants) / sizeof(uint32_t));
	desc.output_merger_state.addRenderTarget(kSceneLightingFormat);
	desc.output_merger_state.depth_stencil.depth_enable = false;
	desc.output_merger_state.depth_stencil.depth_write = false;
	IPipelineState* trace_pipeline_state = pipeline_state_manager.createPipelineState(desc);
	ASSERT_MSG_RETURN_NULL(trace_pipeline_state, "Failed to create the screen-space global illumination pipeline");

	desc.shader_state.shader_name = "ssgi_filter";
	desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 7 } });
	desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, kFilterConstantCount);
	IPipelineState* filter_pipeline_state = pipeline_state_manager.createPipelineState(desc);
	ASSERT_MSG_RETURN_NULL(filter_pipeline_state, "Failed to create the screen-space global illumination filter pipeline");

	desc.shader_state.shader_name = "ssgi_composite";
	desc.resource_layout_state = {};
	desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 1 } });
	desc.output_merger_state.render_targets[0].blend = EBlendMode::kAdditiveRgb;
	IPipelineState* composite_pipeline_state = pipeline_state_manager.createPipelineState(desc);
	ASSERT_MSG_RETURN_NULL(composite_pipeline_state, "Failed to create the screen-space global illumination composite pipeline");
	return std::unique_ptr<ScreenSpaceGlobalIlluminationPass>(
		new ScreenSpaceGlobalIlluminationPass(render_device, *trace_pipeline_state, *filter_pipeline_state, *composite_pipeline_state));
}


void ScreenSpaceGlobalIlluminationPass::resize(uint32_t width, uint32_t height, FrameTargetResize& targets)
{
	ITexture::Desc desc = {};
	desc.width = width;
	desc.height = height;
	desc.format = kSceneLightingFormat;
	desc.render_target = true;
	targets.allocate(raw_indirect_lighting_, desc, "ScreenSpaceIndirectLightingRaw");
	targets.allocate(indirect_lighting_, desc, "ScreenSpaceIndirectLighting");
}


void ScreenSpaceGlobalIlluminationPass::execute(const scene::Camera& camera, const ScreenSpaceGlobalIlluminationInputs& inputs,
	EScreenSpaceNoisePattern noise_pattern, uint32_t ray_count) const
{
	PROFILE_CPU("Screen-space global illumination");
	const GlobalIlluminationConstants constants = {
		camera.buildInverseViewProjection(camera.getPosition()), camera.getViewProjectionMatrix(), camera.getNearPlane(), camera.getFarPlane(),
		noise_pattern, std::clamp(ray_count, kMinSsgiRayCount, kMaxSsgiRayCount)
	};

	ITexture& raw_output = *raw_indirect_lighting_;
	ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, "Screen-space global illumination");
	commands.transitionTexture(inputs.depth, EResourceState::kDepthWrite, EResourceState::kShaderResource);
	commands.transitionTexture(raw_output, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	commands.setRenderTarget(raw_output);
	commands.setPipelineState(trace_pipeline_state_);
	commands.setFullscreenViewport(raw_output);
	commands.setDescriptorSet(0, {
		DescriptorResource::textureSRV(&inputs.depth), DescriptorResource::textureSRV(&inputs.world_normal),
		DescriptorResource::textureSRV(&inputs.opaque_lighting), DescriptorResource::textureSRV(&inputs.base_color),
		DescriptorResource::textureSRV(&inputs.material), DescriptorResource::textureSRV(&inputs.geometric_normal),
		DescriptorResource::textureSRV(&inputs.emissive), DescriptorResource::textureSRV(&inputs.specular)
	});
	commands.setGraphicsRoot32BitConstants(1, sizeof(GlobalIlluminationConstants) / sizeof(uint32_t), &constants);
	commands.draw(3, 0);
	commands.transitionTexture(raw_output, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	render_device_.submitCommandList(commands);

	ITexture& output = *indirect_lighting_;
	ICommandList& filter_commands = render_device_.acquireCommandList(ECommandListType::kDirect, "SSGI filter");
	filter_commands.transitionTexture(output, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	filter_commands.setRenderTarget(output);
	filter_commands.setPipelineState(filter_pipeline_state_);
	filter_commands.setFullscreenViewport(output);
	filter_commands.setDescriptorSet(0, {
		DescriptorResource::textureSRV(&raw_output), DescriptorResource::textureSRV(&inputs.depth),
		DescriptorResource::textureSRV(&inputs.world_normal), DescriptorResource::textureSRV(&inputs.base_color),
		DescriptorResource::textureSRV(&inputs.material), DescriptorResource::textureSRV(&inputs.emissive),
		DescriptorResource::textureSRV(&inputs.specular)
	});
	filter_commands.setGraphicsRoot32BitConstants(1, kFilterConstantCount, &constants.inverse_view_projection);
	filter_commands.draw(3, 0);
	filter_commands.transitionTexture(output, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	filter_commands.transitionTexture(inputs.depth, EResourceState::kShaderResource, EResourceState::kDepthWrite);
	render_device_.submitCommandList(filter_commands);
}


void ScreenSpaceGlobalIlluminationPass::clearOutput() const
{
	ITexture& output = *indirect_lighting_;
	ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, "Clear indirect lighting");
	commands.transitionTexture(output, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	commands.clearRenderTarget(output, 0.0f, 0.0f, 0.0f, 0.0f);
	commands.transitionTexture(output, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	render_device_.submitCommandList(commands);
}


void ScreenSpaceGlobalIlluminationPass::composite(ITexture& opaque_lighting) const
{
	ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, "SSGI composite");
	commands.transitionTexture(opaque_lighting, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	commands.setRenderTarget(opaque_lighting);
	commands.setPipelineState(composite_pipeline_state_);
	commands.setFullscreenViewport(opaque_lighting);
	commands.setDescriptorSet(0, { DescriptorResource::textureSRV(indirect_lighting_) });
	commands.draw(3, 0);
	commands.transitionTexture(opaque_lighting, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	render_device_.submitCommandList(commands);
}


ScreenSpaceGlobalIlluminationPass::ScreenSpaceGlobalIlluminationPass(
	IRenderDevice& render_device, IPipelineState& trace_pipeline_state, IPipelineState& filter_pipeline_state,
	IPipelineState& composite_pipeline_state)
	: render_device_(render_device)
	, trace_pipeline_state_(trace_pipeline_state)
	, filter_pipeline_state_(filter_pipeline_state)
	, composite_pipeline_state_(composite_pipeline_state)
{}

}  // namespace render
