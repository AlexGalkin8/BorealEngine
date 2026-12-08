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
#include <cmath>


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
	float max_trace_distance;
	uint32_t sequence_frame;
};

static_assert(sizeof(GlobalIlluminationConstants) == 38 * sizeof(uint32_t));

struct TemporalFilterConstants
{
	math::Matrix4x4 inverse_view_projection;
	math::Matrix4x4 previous_view_projection;
	float near_plane;
	float far_plane;
	uint32_t history_valid;
};

static_assert(sizeof(TemporalFilterConstants) == 35 * sizeof(uint32_t));

constexpr uint32_t kFilterConstantCount = 16;
constexpr uint32_t kSequenceFrameCount = 64;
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

	GraphicsPipelineDesc temporal_desc = desc;
	temporal_desc.shader_state.addDefine(L"SSGI_TEMPORAL", L"1");
	temporal_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 10 } });
	temporal_desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(TemporalFilterConstants) / sizeof(uint32_t));
	temporal_desc.output_merger_state.addRenderTarget(kSceneLightingFormat);
	IPipelineState* temporal_filter_pipeline_state = pipeline_state_manager.createPipelineState(temporal_desc);
	ASSERT_MSG_RETURN_NULL(temporal_filter_pipeline_state, "Failed to create the temporal SSGI filter pipeline");

	desc.shader_state.shader_name = "ssgi_composite";
	desc.resource_layout_state = {};
	desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 1 } });
	desc.output_merger_state.render_targets[0].blend = EBlendMode::kAdditiveRgb;
	IPipelineState* composite_pipeline_state = pipeline_state_manager.createPipelineState(desc);
	ASSERT_MSG_RETURN_NULL(composite_pipeline_state, "Failed to create the screen-space global illumination composite pipeline");
	return std::unique_ptr<ScreenSpaceGlobalIlluminationPass>(
		new ScreenSpaceGlobalIlluminationPass(render_device, *trace_pipeline_state, *filter_pipeline_state,
			*temporal_filter_pipeline_state, *composite_pipeline_state));
}


void ScreenSpaceGlobalIlluminationPass::resize(uint32_t width, uint32_t height, FrameTargetResize& targets)
{
	ITexture::Desc desc = {};
	desc.width = width;
	desc.height = height;
	desc.format = kSceneLightingFormat;
	desc.render_target = true;
	targets.allocate(raw_indirect_lighting_, desc, "ScreenSpaceIndirectLightingRaw");
	targets.allocate(indirect_lighting_[0], desc, "ScreenSpaceIndirectLighting0");
	targets.allocate(indirect_lighting_[1], desc, "ScreenSpaceIndirectLighting1");
	targets.allocate(history_surface_[0], desc, "SsgiHistorySurface0");
	targets.allocate(history_surface_[1], desc, "SsgiHistorySurface1");
}


void ScreenSpaceGlobalIlluminationPass::invalidateHistory()
{
	history_valid_ = false;
	sequence_frame_ = 0;
}


void ScreenSpaceGlobalIlluminationPass::execute(const scene::Camera& camera, const ScreenSpaceGlobalIlluminationInputs& inputs,
	const math::Matrix4x4& previous_view_projection, const RenderPassSettings& passes, ELightingModel lighting_model)
{
	PROFILE_CPU("Screen-space global illumination");
	const float trace_distance = std::isfinite(passes.ssgi_max_trace_distance)
		? std::clamp(passes.ssgi_max_trace_distance, kMinSsgiTraceDistance, kMaxSsgiTraceDistance) : kDefaultSsgiTraceDistance;
	const uint32_t ray_count = std::clamp(passes.ssgi_ray_count, kMinSsgiRayCount, kMaxSsgiRayCount);
	const HistorySettings settings = { passes.ssgi_noise_pattern, lighting_model, ray_count, trace_distance };
	if (!passes.ssgi_temporal || settings != history_settings_)
	{
		invalidateHistory();
	}
	history_settings_ = settings;
	const GlobalIlluminationConstants constants = {
		camera.buildInverseViewProjection(camera.getPosition()), camera.getViewProjectionMatrix(), camera.getNearPlane(), camera.getFarPlane(),
		passes.ssgi_noise_pattern, ray_count, trace_distance, sequence_frame_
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
		DescriptorResource::textureSRV(&inputs.source_lighting), DescriptorResource::textureSRV(&inputs.base_color),
		DescriptorResource::textureSRV(&inputs.material), DescriptorResource::textureSRV(&inputs.geometric_normal),
		DescriptorResource::textureSRV(&inputs.emissive), DescriptorResource::textureSRV(&inputs.specular)
	});
	commands.setGraphicsRoot32BitConstants(1, sizeof(GlobalIlluminationConstants) / sizeof(uint32_t), &constants);
	commands.draw(3, 0);
	commands.transitionTexture(raw_output, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	render_device_.submitCommandList(commands);

	const uint32_t history_index = output_index_;
	output_index_ = passes.ssgi_temporal ? 1 - history_index : 0;
	ITexture& output = *indirect_lighting_[output_index_];
	ICommandList& filter_commands = render_device_.acquireCommandList(ECommandListType::kDirect, "SSGI filter");
	filter_commands.transitionTexture(output, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	filter_commands.setFullscreenViewport(output);
	const auto bind_filter_inputs = [&](const auto&... history)
	{
		filter_commands.setDescriptorSet(0, {
			DescriptorResource::textureSRV(&raw_output), DescriptorResource::textureSRV(&inputs.depth),
			DescriptorResource::textureSRV(&inputs.world_normal), DescriptorResource::textureSRV(&inputs.base_color),
			DescriptorResource::textureSRV(&inputs.material), DescriptorResource::textureSRV(&inputs.emissive),
			DescriptorResource::textureSRV(&inputs.specular), history...
		});
	};
	if (passes.ssgi_temporal)
	{
		ITexture& surface = *history_surface_[output_index_];
		filter_commands.transitionTexture(surface, EResourceState::kShaderResource, EResourceState::kRenderTarget);
		filter_commands.setRenderTargets({ &output, &surface });
		filter_commands.setPipelineState(temporal_filter_pipeline_state_);
		bind_filter_inputs(DescriptorResource::textureSRV(&inputs.motion_vectors), DescriptorResource::textureSRV(indirect_lighting_[history_index]),
			DescriptorResource::textureSRV(history_surface_[history_index]));
		const TemporalFilterConstants filter_constants = { constants.inverse_view_projection, previous_view_projection,
			constants.near_plane, constants.far_plane, history_valid_ ? 1u : 0u };
		filter_commands.setGraphicsRoot32BitConstants(1, sizeof(TemporalFilterConstants) / sizeof(uint32_t), &filter_constants);
		filter_commands.draw(3, 0);
		filter_commands.transitionTexture(surface, EResourceState::kRenderTarget, EResourceState::kShaderResource);
		sequence_frame_ = (sequence_frame_ + 1) % kSequenceFrameCount;
		history_valid_ = true;
	}
	else
	{
		filter_commands.setRenderTarget(output);
		filter_commands.setPipelineState(filter_pipeline_state_);
		bind_filter_inputs();
		filter_commands.setGraphicsRoot32BitConstants(1, kFilterConstantCount, &constants.inverse_view_projection);
		filter_commands.draw(3, 0);
	}
	filter_commands.transitionTexture(output, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	filter_commands.transitionTexture(inputs.depth, EResourceState::kShaderResource, EResourceState::kDepthWrite);
	render_device_.submitCommandList(filter_commands);
}


void ScreenSpaceGlobalIlluminationPass::clearOutput(bool raw) const
{
	ITexture& output = *(raw ? raw_indirect_lighting_ : indirect_lighting_[output_index_]);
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
	commands.setDescriptorSet(0, { DescriptorResource::textureSRV(indirect_lighting_[output_index_]) });
	commands.draw(3, 0);
	commands.transitionTexture(opaque_lighting, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	render_device_.submitCommandList(commands);
}


ScreenSpaceGlobalIlluminationPass::ScreenSpaceGlobalIlluminationPass(
	IRenderDevice& render_device, IPipelineState& trace_pipeline_state, IPipelineState& filter_pipeline_state,
	IPipelineState& temporal_filter_pipeline_state, IPipelineState& composite_pipeline_state)
	: render_device_(render_device)
	, trace_pipeline_state_(trace_pipeline_state)
	, filter_pipeline_state_(filter_pipeline_state)
	, temporal_filter_pipeline_state_(temporal_filter_pipeline_state)
	, composite_pipeline_state_(composite_pipeline_state)
{}

}  // namespace render
