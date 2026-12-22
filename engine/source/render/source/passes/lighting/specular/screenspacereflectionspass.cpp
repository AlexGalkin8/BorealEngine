#include "screenspacereflectionspass.hpp"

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
#include <cmath>


namespace render {

namespace {

struct ReflectionConstants
{
	math::Matrix4x4 inverse_view_projection;
	math::Matrix4x4 view_projection;
	math::Vector3 camera_position;
	float near_plane;
	float far_plane;
	float max_trace_distance;
	EScreenSpaceNoisePattern noise_pattern;
	uint32_t step_count;
	uint32_t pyramid_mips;
};

static_assert(sizeof(ReflectionConstants) == 41 * sizeof(uint32_t));

struct ReflectionCompositeConstants
{
	uint32_t use_ssr;
	uint32_t use_software_specular;
	EReflectionCompositeOutput output;
	uint32_t software_contains_ssr;
};

static_assert(sizeof(ReflectionCompositeConstants) == 4 * sizeof(uint32_t));

}  // namespace


std::unique_ptr<ScreenSpaceReflectionsPass> ScreenSpaceReflectionsPass::create(
	IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager)
{
	GraphicsPipelineDesc desc = {};
	desc.shader_state.shader_name = "screen_space_reflections";
	desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 5 } });
	desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(ReflectionConstants) / sizeof(uint32_t));
	desc.output_merger_state.addRenderTarget(kScreenSpaceReflectionHitFormat);
	desc.output_merger_state.depth_stencil.depth_enable = false;
	desc.output_merger_state.depth_stencil.depth_write = false;
	IPipelineState* pipeline_state = pipeline_state_manager.createPipelineState(desc);
	ASSERT_MSG_RETURN_NULL(pipeline_state, "Failed to create the screen-space reflections pipeline");
	desc.shader_state.shader_name = "ssr_composite";
#ifndef BOREAL_DEPLOY
	desc.shader_state.addDefine(L"REFLECTION_DEBUG_OUTPUT", L"1");
#endif
	desc.resource_layout_state = {};
	desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 5 } });
	desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(ReflectionCompositeConstants) / sizeof(uint32_t));
	desc.output_merger_state = {};
	desc.output_merger_state.addRenderTarget(kSceneLightingFormat);
	desc.output_merger_state.depth_stencil.depth_enable = false;
	desc.output_merger_state.depth_stencil.depth_write = false;
	IPipelineState* composite_pipeline_state = pipeline_state_manager.createPipelineState(desc);
	ASSERT_MSG_RETURN_NULL(composite_pipeline_state, "Failed to create the screen-space reflections composite pipeline");
	return std::unique_ptr<ScreenSpaceReflectionsPass>(
		new ScreenSpaceReflectionsPass(render_device, *pipeline_state, *composite_pipeline_state));
}


void ScreenSpaceReflectionsPass::resize(uint32_t width, uint32_t height, FrameTargetResize& targets)
{
	stageTargets(width, height, targets, hit_texture_ != nullptr, composited_color_ != nullptr);
}


bool ScreenSpaceReflectionsPass::prepareTargets(const ITexture& lighting, bool trace, bool composite)
{
	if (trace == static_cast<bool>(hit_texture_) && composite == static_cast<bool>(composited_color_))
	{
		return true;
	}
	FrameTargetResize targets(render_device_.getResourceManager());
	stageTargets(lighting.getWidth(), lighting.getHeight(), targets, trace, composite);
	return targets.apply();
}


void ScreenSpaceReflectionsPass::stageTargets(uint32_t width, uint32_t height, FrameTargetResize& targets, bool trace, bool composite)
{
	targets.requireColorTarget(hit_texture_, trace, width, height, kScreenSpaceReflectionHitFormat, "ScreenSpaceReflectionHits",
		EGpuMemoryGroup::kReflections);
	targets.requireColorTarget(composited_color_, composite, width, height, kSceneLightingFormat, "SsrCompositedColor",
		EGpuMemoryGroup::kReflections);
}


bool ScreenSpaceReflectionsPass::execute(const scene::Camera& camera, const ScreenSpaceReflectionsInputs& inputs,
	float max_trace_distance, EScreenSpaceNoisePattern noise_pattern, uint32_t step_count) const
{
	PROFILE_CPU("Screen-space reflections");
	const float trace_distance = std::isfinite(max_trace_distance)
		? std::clamp(max_trace_distance, kMinSsrTraceDistance, kMaxSsrTraceDistance) : kDefaultSsrTraceDistance;
	const uint32_t trace_step_count = step_count == kAutoSsrStepCount ? kAutoSsrStepCount : std::clamp(step_count, kMinSsrStepCount, kMaxSsrStepCount);
	const ReflectionConstants constants = {
		camera.buildInverseViewProjection(camera.getPosition()), camera.getViewProjectionMatrix(), camera.getPosition(),
		camera.getNearPlane(), camera.getFarPlane(), trace_distance, noise_pattern, trace_step_count,
		inputs.depth_pyramid ? inputs.depth_pyramid->getDesc().mipCount : 0u
	};

	ITexture& hits = *hit_texture_;
	ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, "Screen-space reflections");
	commands.requireTextureState(inputs.depth, EResourceState::kShaderResource);
	commands.requireTextureState(hits, EResourceState::kRenderTarget);
	commands.setRenderTarget(hits);
	commands.setPipelineState(pipeline_state_);
	commands.setFullscreenViewport(hits);
	commands.setDescriptorSet(0, {
		DescriptorResource::textureSRV(&inputs.depth), DescriptorResource::textureSRV(&inputs.world_normal),
		DescriptorResource::textureSRV(&inputs.material),
		DescriptorResource::textureSRV(inputs.depth_pyramid ? inputs.depth_pyramid : &inputs.depth),
		DescriptorResource::textureSRV(inputs.geometric_normal ? inputs.geometric_normal : &inputs.material)
	});
	commands.setGraphicsRoot32BitConstants(1, sizeof(ReflectionConstants) / sizeof(uint32_t), &constants);
	commands.draw(3, 0);
	commands.requireTextureState(hits, EResourceState::kShaderResource);
	const bool succeeded = !commands.hasDescriptorBindingFailure();
	render_device_.submitCommandList(commands);
	return succeeded;
}


ITexture& ScreenSpaceReflectionsPass::composite(const ITexture& opaque_hdr, const ITexture& specular_ibl, const ITexture& specular_response,
	const ITexture* software_specular, bool use_ssr, bool software_contains_ssr, EReflectionCompositeOutput output_mode) const
{
	ITexture& output = *composited_color_;
	ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, "Reflection composite");
	commands.requireTextureState(output, EResourceState::kRenderTarget);
	commands.setRenderTarget(output);
	commands.setPipelineState(composite_pipeline_state_);
	commands.setFullscreenViewport(output);
	commands.setDescriptorSet(0, {
		DescriptorResource::textureSRV(&opaque_hdr), DescriptorResource::textureSRV(use_ssr ? hit_texture_.get() : &opaque_hdr),
		DescriptorResource::textureSRV(&specular_ibl), DescriptorResource::textureSRV(&specular_response),
		DescriptorResource::textureSRV(software_specular ? software_specular : &specular_ibl)
	});
	const ReflectionCompositeConstants constants{ use_ssr ? 1u : 0u, software_specular ? 1u : 0u, output_mode, software_contains_ssr ? 1u : 0u };
	commands.setGraphicsRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
	commands.draw(3, 0);
	commands.requireTextureState(output, EResourceState::kShaderResource);
	render_device_.submitCommandList(commands);
	return output;
}


ScreenSpaceReflectionsPass::ScreenSpaceReflectionsPass(
	IRenderDevice& render_device, IPipelineState& pipeline_state, IPipelineState& composite_pipeline_state)
	: render_device_(render_device)
	, pipeline_state_(pipeline_state)
	, composite_pipeline_state_(composite_pipeline_state)
{}

}  // namespace render
