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
	uint32_t pyramid_mips;
};

static_assert(sizeof(GlobalIlluminationConstants) == 39 * sizeof(uint32_t));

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
	desc.shader_state.shader_name = "gi/screen_space_global_illumination";
	desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 9 } });
	desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(GlobalIlluminationConstants) / sizeof(uint32_t));
	desc.output_merger_state.addRenderTarget(kSceneLightingFormat);
	desc.output_merger_state.depth_stencil.depth_enable = false;
	desc.output_merger_state.depth_stencil.depth_write = false;
	IPipelineState* trace_pipeline_state = pipeline_state_manager.createPipelineState(desc);
	ASSERT_MSG_RETURN_NULL(trace_pipeline_state, "Failed to create the screen-space global illumination pipeline");

	GraphicsPipelineDesc hybrid_trace_desc = desc;
	hybrid_trace_desc.shader_state.addDefine(L"SSGI_RSM_SOURCE", L"1");
	hybrid_trace_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 10 } });
	hybrid_trace_desc.output_merger_state.addRenderTarget(kSceneLightingFormat);
	IPipelineState* hybrid_trace_pipeline_state = pipeline_state_manager.createPipelineState(hybrid_trace_desc);
	ASSERT_MSG_RETURN_NULL(hybrid_trace_pipeline_state, "Failed to create the hybrid global illumination trace pipeline");

	desc.shader_state.shader_name = "gi/ssgi_filter";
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

	desc.shader_state.shader_name = "gi/ssgi_composite";
	desc.resource_layout_state = {};
	desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 1 } });
	desc.output_merger_state.render_targets[0].blend = EBlendMode::kAdditiveRgb;
	IPipelineState* composite_pipeline_state = pipeline_state_manager.createPipelineState(desc);
	ASSERT_MSG_RETURN_NULL(composite_pipeline_state, "Failed to create the screen-space global illumination composite pipeline");

	desc.shader_state.addDefine(L"SSGI_RSM_HYBRID", L"1");
	desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 5 } });
	desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, 1);
	IPipelineState* hybrid_composite_pipeline_state = pipeline_state_manager.createPipelineState(desc);
	desc.output_merger_state.render_targets[0].blend = EBlendMode::kDisabled;
	IPipelineState* hybrid_indirect_pipeline_state = pipeline_state_manager.createPipelineState(desc);
	ASSERT_MSG_RETURN_NULL(hybrid_composite_pipeline_state && hybrid_indirect_pipeline_state,
		"Failed to create hybrid global illumination pipelines");

	return std::unique_ptr<ScreenSpaceGlobalIlluminationPass>(
		new ScreenSpaceGlobalIlluminationPass(render_device, { *trace_pipeline_state, *hybrid_trace_pipeline_state, *filter_pipeline_state,
			*temporal_filter_pipeline_state, *composite_pipeline_state, *hybrid_composite_pipeline_state, *hybrid_indirect_pipeline_state }));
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
	if (raw_rsm_lighting_)
	{
		allocateHybridTargets(width, height, targets);
	}
}


void ScreenSpaceGlobalIlluminationPass::allocateHybridTargets(uint32_t width, uint32_t height, FrameTargetResize& targets)
{
	ITexture::Desc desc = {};
	desc.width = width;
	desc.height = height;
	desc.format = kSceneLightingFormat;
	desc.render_target = true;
	targets.allocate(raw_rsm_lighting_, desc, "SsgiRsmIndirectRaw");
	targets.allocate(rsm_lighting_[0], desc, "SsgiRsmIndirect0");
	targets.allocate(rsm_lighting_[1], desc, "SsgiRsmIndirect1");
}


void ScreenSpaceGlobalIlluminationPass::invalidateHistory()
{
	history_valid_ = false;
	sequence_frame_ = 0;
}


void ScreenSpaceGlobalIlluminationPass::execute(const scene::Camera& camera, const GlobalIlluminationInputs& inputs,
	const math::Matrix4x4& previous_view_projection, const RenderPassSettings& passes, ELightingModel lighting_model)
{
	PROFILE_CPU("Screen-space global illumination");
	const float trace_distance = std::isfinite(passes.ssgi_max_trace_distance)
		? std::clamp(passes.ssgi_max_trace_distance, kMinSsgiTraceDistance,
			inputs.depth_pyramid ? kMaxSsgiHierarchicalTraceDistance : kMaxSsgiTraceDistance) : kDefaultSsgiTraceDistance;
	const uint32_t ray_count = std::clamp(passes.ssgi_ray_count, kMinSsgiRayCount, kMaxSsgiRayCount);
	const bool use_rsm_source = inputs.rsm_source_lighting != nullptr;
	HistorySettings settings = { passes.ssgi_noise_pattern, lighting_model, ray_count, trace_distance, inputs.depth_pyramid != nullptr };
	for (size_t index = 0; index < inputs.rsm_light_indices.size(); ++index)
	{
		// A change in the captured light set moves terms between the two histories.
		settings.rsm_light_keys[index] = inputs.rsm_light_indices[index] + 1;
	}
	if (!passes.ssgi_temporal || settings != history_settings_)
	{
		invalidateHistory();
	}
	history_settings_ = settings;
	const GlobalIlluminationConstants constants = {
		camera.buildInverseViewProjection(camera.getPosition()), camera.getViewProjectionMatrix(), camera.getNearPlane(), camera.getFarPlane(),
		passes.ssgi_noise_pattern, ray_count, trace_distance, sequence_frame_, inputs.depth_pyramid ? inputs.depth_pyramid->getDesc().mipCount : 0u
	};

	ITexture& raw_output = *raw_indirect_lighting_;
	ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, "Screen-space global illumination");
	commands.transitionTexture(inputs.depth, EResourceState::kDepthWrite, EResourceState::kShaderResource);
	commands.transitionTexture(raw_output, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	if (use_rsm_source)
	{
		commands.transitionTexture(*raw_rsm_lighting_, EResourceState::kShaderResource, EResourceState::kRenderTarget);
		commands.setRenderTargets({ &raw_output, raw_rsm_lighting_ });
		commands.setPipelineState(pipelines_.hybrid_trace);
	}
	else
	{
		commands.setRenderTarget(raw_output);
		commands.setPipelineState(pipelines_.trace);
	}
	commands.setFullscreenViewport(raw_output);
	const DescriptorResource trace_inputs[] = {
		DescriptorResource::textureSRV(&inputs.depth), DescriptorResource::textureSRV(&inputs.world_normal),
		DescriptorResource::textureSRV(&inputs.source_lighting), DescriptorResource::textureSRV(&inputs.base_color),
		DescriptorResource::textureSRV(&inputs.material), DescriptorResource::textureSRV(&inputs.geometric_normal),
		DescriptorResource::textureSRV(&inputs.emissive), DescriptorResource::textureSRV(&inputs.specular),
		DescriptorResource::textureSRV(inputs.depth_pyramid ? inputs.depth_pyramid : &inputs.depth),
		DescriptorResource::textureSRV(inputs.rsm_source_lighting)
	};
	commands.setDescriptorSet(0, std::span(trace_inputs).first(use_rsm_source ? 10 : 9));
	commands.setGraphicsRoot32BitConstants(1, sizeof(GlobalIlluminationConstants) / sizeof(uint32_t), &constants);
	commands.draw(3, 0);
	commands.transitionTexture(raw_output, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	if (use_rsm_source)
	{
		commands.transitionTexture(*raw_rsm_lighting_, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	}
	render_device_.submitCommandList(commands);

	const uint32_t history_index = output_index_;
	output_index_ = passes.ssgi_temporal ? 1 - history_index : 0;
	ICommandList& filter_commands = render_device_.acquireCommandList(ECommandListType::kDirect, "SSGI filter");
	filter_commands.setFullscreenViewport(raw_output);
	ITexture* surface = passes.ssgi_temporal ? history_surface_[output_index_] : nullptr;
	const TemporalFilterConstants filter_constants = { constants.inverse_view_projection, previous_view_projection,
		constants.near_plane, constants.far_plane, history_valid_ ? 1u : 0u };
	if (surface)
	{
		filter_commands.transitionTexture(*surface, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	}
	const auto filter = [&](const ITexture& incoming, const std::array<ITexture*, 2>& lighting)
	{
		ITexture& output = *lighting[output_index_];
		filter_commands.transitionTexture(output, EResourceState::kShaderResource, EResourceState::kRenderTarget);
		const DescriptorResource filter_inputs[] = {
			DescriptorResource::textureSRV(&incoming), DescriptorResource::textureSRV(&inputs.depth),
			DescriptorResource::textureSRV(&inputs.world_normal), DescriptorResource::textureSRV(&inputs.base_color),
			DescriptorResource::textureSRV(&inputs.material), DescriptorResource::textureSRV(&inputs.emissive),
			DescriptorResource::textureSRV(&inputs.specular), DescriptorResource::textureSRV(&inputs.motion_vectors),
			DescriptorResource::textureSRV(lighting[history_index]), DescriptorResource::textureSRV(history_surface_[history_index])
		};
		if (surface)
		{
			filter_commands.setRenderTargets({ &output, surface });
			filter_commands.setPipelineState(pipelines_.temporal_filter);
			filter_commands.setDescriptorSet(0, filter_inputs);
			filter_commands.setGraphicsRoot32BitConstants(1, sizeof(TemporalFilterConstants) / sizeof(uint32_t), &filter_constants);
		}
		else
		{
			filter_commands.setRenderTarget(output);
			filter_commands.setPipelineState(pipelines_.filter);
			filter_commands.setDescriptorSet(0, std::span(filter_inputs).first(7));
			filter_commands.setGraphicsRoot32BitConstants(1, kFilterConstantCount, &constants.inverse_view_projection);
		}
		filter_commands.draw(3, 0);
		filter_commands.transitionTexture(output, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	};
	filter(raw_output, indirect_lighting_);
	if (use_rsm_source)
	{
		// Both inputs have the same receiver and ray coverage, so they share one surface history.
		filter(*raw_rsm_lighting_, rsm_lighting_);
	}
	if (surface)
	{
		filter_commands.transitionTexture(*surface, EResourceState::kRenderTarget, EResourceState::kShaderResource);
		sequence_frame_ = (sequence_frame_ + 1) % kSequenceFrameCount;
		history_valid_ = true;
	}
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


void ScreenSpaceGlobalIlluminationPass::composite(ITexture& lighting_target, const ITexture* rsm_lighting,
	const ITexture* rsm_source_lighting, bool indirect_only) const
{
	const char* label = rsm_lighting ? "Hybrid GI composite" : "SSGI composite";
	ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, label);
	commands.transitionTexture(lighting_target, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	commands.setRenderTarget(lighting_target);
	commands.setFullscreenViewport(lighting_target);
	const ITexture* indirect_lighting = indirect_lighting_[output_index_];
	if (rsm_lighting)
	{
		// The temporal filter stores ray confidence alongside receiver depth and normal.
		const ITexture* confidence = history_valid_ ? history_surface_[output_index_] : indirect_lighting;
		const float confidence_offset = history_valid_ ? 0.0f : 1.0f;
		commands.setPipelineState(indirect_only ? pipelines_.hybrid_indirect : pipelines_.hybrid_composite);
		commands.setDescriptorSet(0, { DescriptorResource::textureSRV(indirect_lighting), DescriptorResource::textureSRV(rsm_lighting),
			DescriptorResource::textureSRV(confidence), DescriptorResource::textureSRV(rsm_lighting_[output_index_]),
			DescriptorResource::textureSRV(rsm_source_lighting) });
		commands.setGraphicsRoot32BitConstants(1, 1, &confidence_offset);
	}
	else
	{
		commands.setPipelineState(pipelines_.composite);
		commands.setDescriptorSet(0, { DescriptorResource::textureSRV(indirect_lighting) });
	}
	commands.draw(3, 0);
	commands.transitionTexture(lighting_target, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	render_device_.submitCommandList(commands);
}


ScreenSpaceGlobalIlluminationPass::ScreenSpaceGlobalIlluminationPass(IRenderDevice& render_device, const PipelineStates& pipelines)
	: render_device_(render_device)
	, pipelines_(pipelines)
{}

}  // namespace render
