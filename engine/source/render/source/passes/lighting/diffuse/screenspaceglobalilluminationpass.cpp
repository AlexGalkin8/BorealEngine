#include "indirectdiffuse.hpp"
#include "staticmeshdraw.hpp"
#include "screenspaceglobalilluminationpass.hpp"

#include "deferredrenderformats.hpp"
#include "frametargetresize.hpp"
#include "rendergraph/rendergraph.hpp"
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
	desc.shader_state.shader_name = "lighting/diffuse/screen_space_global_illumination";
	desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 9 } });
	desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(GlobalIlluminationConstants) / sizeof(uint32_t));
	desc.output_merger_state.addRenderTarget(kSceneLightingFormat);
	desc.output_merger_state.depth_stencil.depth_enable = false;
	desc.output_merger_state.depth_stencil.depth_write = false;
	IPipelineState* trace_pipeline_state = pipeline_state_manager.createPipelineState(desc);
	ASSERT_MSG_RETURN_NULL(trace_pipeline_state, "Failed to create the screen-space global illumination pipeline");

	desc.shader_state.shader_name = "lighting/diffuse/ssgi_filter";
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

	desc.shader_state.shader_name = "lighting/diffuse/ssgi_composite";
	desc.resource_layout_state = {};
	desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 1 } });
	desc.output_merger_state.render_targets[0].blend = EBlendMode::kAdditiveRgb;
	IPipelineState* composite_pipeline_state = pipeline_state_manager.createPipelineState(desc);
	ASSERT_MSG_RETURN_NULL(composite_pipeline_state, "Failed to create the screen-space global illumination composite pipeline");

	return std::unique_ptr<ScreenSpaceGlobalIlluminationPass>(
		new ScreenSpaceGlobalIlluminationPass(render_device, { *trace_pipeline_state, *filter_pipeline_state,
			*temporal_filter_pipeline_state, *composite_pipeline_state }));
}


void ScreenSpaceGlobalIlluminationPass::resize(uint32_t width, uint32_t height, FrameTargetResize& targets)
{
	if (indirect_lighting_[0])
	{
		stageTargets(width, height, targets, true);
	}
}


bool ScreenSpaceGlobalIlluminationPass::prepareTargets(const ITexture& lighting, bool needed)
{
	if (needed == static_cast<bool>(indirect_lighting_[0]))
	{
		return true;
	}
	invalidateHistory();
	FrameTargetResize targets(render_device_.getResourceManager());
	stageTargets(lighting.getWidth(), lighting.getHeight(), targets, needed);
	return targets.apply();
}


void ScreenSpaceGlobalIlluminationPass::stageTargets(uint32_t width, uint32_t height, FrameTargetResize& targets, bool needed)
{
	targets.requireColorTarget(indirect_lighting_[0], needed, width, height, kSceneLightingFormat, "ScreenSpaceIndirectLighting0",
		EGpuMemoryGroup::kGI);
	targets.requireColorTarget(indirect_lighting_[1], needed, width, height, kSceneLightingFormat, "ScreenSpaceIndirectLighting1",
		EGpuMemoryGroup::kGI);
	targets.requireColorTarget(history_surface_[0], needed, width, height, kSceneLightingFormat, "SsgiHistorySurface0", EGpuMemoryGroup::kGI);
	targets.requireColorTarget(history_surface_[1], needed, width, height, kSceneLightingFormat, "SsgiHistorySurface1", EGpuMemoryGroup::kGI);
}


void ScreenSpaceGlobalIlluminationPass::invalidateHistory()
{
	history_valid_ = false;
	sequence_frame_ = 0;
}


bool ScreenSpaceGlobalIlluminationPass::addPasses(GiGraph& gi, ELightingModel lighting_model)
{
	auto& targets = gi.targets;
	auto& graph = targets.graph;
	const auto& diffuse = gi.frame.passes.indirect_diffuse;
	const auto& camera = gi.frame.camera;
	const auto previous_view_projection = gi.frame.motion.previous_view_projection;
	const auto depth = targets.depth;
	const auto raw = graph.createTexture("ScreenSpaceIndirectLightingRaw", graph.getTexture(targets.hdr)->desc, EGpuMemoryGroup::kGI);
	const auto light = graph.createValue("SSGI history");
	gi.screen = raw;
	if (!graph.addPass("Screen-space global illumination", [&](RenderGraphBuilder& builder)
	{
		builder.when([&gi] { return gi.paths.use_ssgi; });
		gi.readReceivers(builder);
		builder.read(depth, EResourceState::kShaderResource);
		if (targets.ssgi_source) builder.read(*targets.ssgi_source);
		builder.write(raw, EResourceState::kRenderTarget);
	}, [=, this, &gi, &camera, &targets](RenderGraphContext& context)
	{
		const auto& inputs = *gi.receivers;
		PROFILE_CPU("Screen-space global illumination");
		const float trace_distance = std::isfinite(diffuse.ssgi_max_trace_distance)
			? std::clamp(diffuse.ssgi_max_trace_distance, kMinSsgiTraceDistance,
				inputs.depth_pyramid ? kMaxSsgiHierarchicalTraceDistance : kMaxSsgiTraceDistance) : kDefaultSsgiTraceDistance;
		const uint32_t ray_count = std::clamp(diffuse.ssgi_ray_count, kMinSsgiRayCount, kMaxSsgiRayCount);
		HistorySettings settings = { diffuse.ssgi_noise_pattern, lighting_model, ray_count, trace_distance, inputs.depth_pyramid != nullptr };
		if (!diffuse.ssgi_temporal || settings != history_settings_)
		{
			invalidateHistory();
		}
		history_settings_ = settings;
		const GlobalIlluminationConstants constants = {
			camera.buildInverseViewProjection(camera.getPosition()), camera.getViewProjectionMatrix(), camera.getNearPlane(), camera.getFarPlane(),
			diffuse.ssgi_noise_pattern, ray_count, trace_distance, sequence_frame_, inputs.depth_pyramid ? inputs.depth_pyramid->getDesc().mipCount : 0u
		};

		raw_indirect_lighting_ = &context.getTexture(raw);
		auto& commands = context.commands;
		auto& raw_output = context.getTexture(raw);
		SET_RENDER_OBJECT_DEBUG_NAME(raw_output, "ScreenSpaceIndirectLightingRaw");
		commands.setRenderTarget(raw_output);
		commands.setPipelineState(pipelines_.trace);
		commands.setFullscreenViewport(raw_output);
		const DescriptorResource trace_inputs[] = {
			DescriptorResource::textureSRV(&inputs.depth), DescriptorResource::textureSRV(&inputs.normal),
			DescriptorResource::textureSRV(&context.getTexture(*targets.ssgi_source)), DescriptorResource::textureSRV(&inputs.base_color),
			DescriptorResource::textureSRV(&inputs.material), DescriptorResource::textureSRV(inputs.geometric_normal),
			DescriptorResource::textureSRV(&inputs.emissive), DescriptorResource::textureSRV(&inputs.specular),
			DescriptorResource::textureSRV(inputs.depth_pyramid ? inputs.depth_pyramid : &inputs.depth),
		};
		commands.setDescriptorSet(0, trace_inputs);
		commands.setGraphicsRoot32BitConstants(1, sizeof(GlobalIlluminationConstants) / sizeof(uint32_t), &constants);
		commands.draw(3, 0);
	})) return false;

	if (!graph.addPass("SSGI filter", [&](RenderGraphBuilder& builder)
	{
		builder.when([&gi] { return gi.paths.use_ssgi; });
		gi.readReceivers(builder);
		builder.read(raw, EResourceState::kShaderResource);
		builder.write(light);
		if (gi.frame.plan.show_indirect) builder.setSideEffect();
	}, [=, this, &gi, &camera](RenderGraphContext& context)
	{
		const auto& inputs = *gi.receivers;
		const auto history_index = output_index_;
		const auto next = diffuse.ssgi_temporal ? 1 - history_index : 0;
		const auto inverse = camera.buildInverseViewProjection(camera.getPosition());
		auto& commands = context.commands;
		auto& raw_output = context.getTexture(raw);
		commands.setFullscreenViewport(raw_output);
		ITexture* surface = diffuse.ssgi_temporal ? history_surface_[next].get() : nullptr;
		const TemporalFilterConstants filter_constants = { inverse, previous_view_projection,
			camera.getNearPlane(), camera.getFarPlane(), history_valid_ ? 1u : 0u };
		ITexture& output = *indirect_lighting_[next];
		const DescriptorResource filter_inputs[] = {
			DescriptorResource::textureSRV(&raw_output), DescriptorResource::textureSRV(&inputs.depth),
			DescriptorResource::textureSRV(&inputs.normal), DescriptorResource::textureSRV(&inputs.base_color),
			DescriptorResource::textureSRV(&inputs.material), DescriptorResource::textureSRV(&inputs.emissive),
			DescriptorResource::textureSRV(&inputs.specular), DescriptorResource::textureSRV(&inputs.motion),
			DescriptorResource::textureSRV(indirect_lighting_[history_index].get()),
			DescriptorResource::textureSRV(history_surface_[history_index].get())
		};
		if (surface)
		{
			commands.setRenderTargets({ &output, surface });
			commands.setPipelineState(pipelines_.temporal_filter);
			commands.setDescriptorSet(0, filter_inputs);
			commands.setGraphicsRoot32BitConstants(1, sizeof(TemporalFilterConstants) / sizeof(uint32_t), &filter_constants);
		}
		else
		{
			commands.setRenderTarget(output);
			commands.setPipelineState(pipelines_.filter);
			commands.setDescriptorSet(0, std::span(filter_inputs).first(7));
			commands.setGraphicsRoot32BitConstants(1, kFilterConstantCount, &inverse);
		}
		commands.draw(3, 0);
		if (surface)
		{
			sequence_frame_ = (sequence_frame_ + 1) % kSequenceFrameCount;
			history_valid_ = true;
		}
		output_index_ = next;
		gi.frame.screen_output = &getOutput(gi.frame.plan.show_ssgi_raw);
	})) return false;

	if (!gi.frame.plan.show_indirect)
	{
		const auto hdr = targets.hdr;
		if (!graph.addPass("SSGI composite", [&](RenderGraphBuilder& builder)
		{
			builder.when([&gi] { return gi.paths.use_ssgi; });
			builder.read(light);
			builder.read(hdr);
			builder.write(hdr, EResourceState::kRenderTarget);
		}, [this, &gi, hdr](RenderGraphContext& context)
		{
			auto& commands = context.commands;
			auto& lighting_target = context.getTexture(hdr);
			commands.setRenderTarget(lighting_target);
			commands.setFullscreenViewport(lighting_target);
			const ITexture* indirect_lighting = indirect_lighting_[output_index_].get();
			commands.setPipelineState(pipelines_.composite);
			commands.setDescriptorSet(0, { DescriptorResource::textureSRV(indirect_lighting) });
			commands.draw(3, 0);
		})) return false;
	}
	return true;
}


ScreenSpaceGlobalIlluminationPass::ScreenSpaceGlobalIlluminationPass(IRenderDevice& render_device, const PipelineStates& pipelines)
	: render_device_(render_device)
	, pipelines_(pipelines)
{}

}  // namespace render
