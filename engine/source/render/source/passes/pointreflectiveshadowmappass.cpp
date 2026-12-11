#include "pointreflectiveshadowmappass.hpp"

#include "deferredrenderformats.hpp"
#include "frametargetresize.hpp"
#include "interface/commandlist.h"
#include "interface/renderdevice.h"
#include "pipelinestatemanager.hpp"
#include "pointshadowpass.hpp"

#include <engine/core/utility/assert.h>
#include <engine/core/utility/log.h>
#include <engine/core/utility/profiler.h>
#include <engine/render/renderer.h>
#include <engine/scene/camera.h>

#include <algorithm>


namespace render {

namespace {

constexpr uint32_t kSampleCount = 256;
// Position and flux followed by the four visibility endpoints from point_rsm_samples.hlsl.
constexpr uint32_t kSampleRows = 6;
constexpr uint32_t kSamplePhaseCount = 256;

struct PointRsmConstants
{
	math::Vector3 light_position;
	float light_radius;
	math::Vector3 light_gain;
	float near_plane;
	uint32_t sample_count;
	uint32_t sample_phase;
};

struct PointRsmTemporalConstants
{
	math::Matrix4x4 inverse_view_projection;
	math::Matrix4x4 previous_view_projection;
	float near_plane;
	float far_plane;
	uint32_t history_valid;
	uint32_t frame_index;
	uint32_t sample_count;
	uint32_t light_count;
	uint32_t gather_divisor;
	uint32_t update_pattern;
	uint32_t pool_size;
};

struct PointRsmReferenceConstants
{
	math::Matrix4x4 inverse_view_projection;
	uint32_t active_sample_count;
};

struct PointRsmResolveConstants
{
	float near_plane;
	float far_plane;
	uint32_t gather_divisor;
	uint32_t sparse_sampling;
};

static_assert(sizeof(PointRsmConstants) == 10 * sizeof(uint32_t));
static_assert(sizeof(PointRsmTemporalConstants) == 41 * sizeof(uint32_t));
static_assert(sizeof(PointRsmReferenceConstants) == 17 * sizeof(uint32_t));
static_assert(sizeof(PointRsmResolveConstants) == 4 * sizeof(uint32_t));

}  // namespace


std::unique_ptr<PointReflectiveShadowMapPass> PointReflectiveShadowMapPass::create(IRenderDevice& render_device,
	IPipelineStateManager& pipeline_state_manager)
{
	GraphicsPipelineDesc desc = {};
	desc.shader_state.shader_name = "point_rsm_samples";
	desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 3 } });
	desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(PointRsmConstants) / sizeof(uint32_t));
	desc.output_merger_state.addRenderTarget(kPointRsmSampleFormat);
	desc.output_merger_state.depth_stencil.depth_enable = false;
	desc.output_merger_state.depth_stencil.depth_write = false;
	IPipelineState* samples = pipeline_state_manager.createPipelineState(desc);

	desc.shader_state.shader_name = "point_rsm_gather";
	desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 10 }, DescriptorRange{ DescriptorType::kSRV, 13, 2 } });
	desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(PointRsmReferenceConstants) / sizeof(uint32_t));
	desc.output_merger_state.render_targets[0].format = kSceneLightingFormat;
	IPipelineState* gather_reference = pipeline_state_manager.createPipelineState(desc);

	desc.output_merger_state.render_targets[0].blend = EBlendMode::kAdditiveRgb;
	IPipelineState* composite_reference = pipeline_state_manager.createPipelineState(desc);

	desc.output_merger_state.render_targets[0].blend = EBlendMode::kDisabled;
	GraphicsPipelineDesc temporal_desc = desc;
	temporal_desc.shader_state.addDefine(L"POINT_RSM_FAST", L"1");
	temporal_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 15 } });
	temporal_desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(PointRsmTemporalConstants) / sizeof(uint32_t));
	temporal_desc.output_merger_state.addRenderTarget(kSceneLightingFormat);
	IPipelineState* gather_temporal = pipeline_state_manager.createPipelineState(temporal_desc);

	desc.shader_state.shader_name = "point_rsm_resolve";
	desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 8 } });
	desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(PointRsmResolveConstants) / sizeof(uint32_t));
	IPipelineState* resolve = pipeline_state_manager.createPipelineState(desc);

	desc.output_merger_state.render_targets[0].blend = EBlendMode::kAdditiveRgb;
	IPipelineState* composite = pipeline_state_manager.createPipelineState(desc);

	ComputePipelineDesc refit_desc = {};
	refit_desc.shader_state.shader_name = "rsm_bvh_refit";
	refit_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 1 }, DescriptorRange{ DescriptorType::kUAV, 0, 2 } });
	refit_desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, 4);
	IPipelineState* refit = pipeline_state_manager.createPipelineState(refit_desc);

	ASSERT_MSG_RETURN_NULL(samples && gather_reference && composite_reference && gather_temporal && resolve && composite && refit,
		"Failed to create the point RSM pipelines");
	const Pipelines pipelines = { *samples, *gather_reference, *composite_reference, *gather_temporal, *resolve, *composite, *refit };
	return std::unique_ptr<PointReflectiveShadowMapPass>(new PointReflectiveShadowMapPass(render_device, pipelines));
}


ITexture* PointReflectiveShadowMapPass::prepare(std::span<const PointReflectiveShadowMap> maps, const scene::Scene* visibility_scene,
	ITexture& lighting_target, EPointRsmOutput output, const RenderPassSettings& settings)
{
	PROFILE_CPU("Prepare Point light RSM");
	ASSERT_MSG_RETURN_NULL(!maps.empty() && maps.size() <= kMaxPointRsmLights, "Point RSM needs at least one completed capture");
	for (const PointReflectiveShadowMap& map : maps)
	{
		ASSERT_MSG_RETURN_NULL(map.light && map.depth && map.reflectance && map.normal, "Incomplete point RSM capture");
	}
	const bool needs_indirect_target = output == EPointRsmOutput::kIndirect ||
		(output == EPointRsmOutput::kGather && settings.point_rsm_full_resolution);
	if (!initTextures(lighting_target.getWidth(), lighting_target.getHeight(), needs_indirect_target, settings) ||
		!visibility_.update(visibility_scene))
	{
		return nullptr;
	}
	return needs_indirect_target ? indirect_lighting_ : &lighting_target;
}


const ITexture& PointReflectiveShadowMapPass::execute(const scene::Camera& camera, std::span<const PointReflectiveShadowMap> maps,
	const PointRsmInputs& inputs, ITexture& target, EPointRsmOutput output, const RenderPassSettings& settings)
{
	PROFILE_CPU("Point light RSM");
	HistorySource source;
	source.light_count = static_cast<uint32_t>(maps.size());
	source.capture_geometry_revision = inputs.capture_geometry_revision;
	source.visibility_revision = visibility_.getRevision();
	source.sample_count = getPointRsmSampleCount(settings.point_rsm_sample_count);
	source.update_pattern = settings.point_rsm_temporal && !settings.point_rsm_full_resolution
		? settings.point_rsm_update_pattern
		: EPointRsmUpdatePattern::kFull;
	for (uint32_t index = 0; index < source.light_count; ++index)
	{
		const PointReflectiveShadowMap& map = maps[index];
		const scene::PointLight& light = *map.light;
		const math::Vector3 color = { std::max(light.color.x, 0.0f), std::max(light.color.y, 0.0f), std::max(light.color.z, 0.0f) };
		source.lights[index] = { light.position, color * light.intensity, light.radius, map.near_plane };
	}
	if (settings.point_rsm_full_resolution || source != history_source_)
	{
		invalidateHistory();
	}
	history_source_ = source;
	const bool vary_sample_positions = settings.point_rsm_temporal && history_valid_ && !settings.point_rsm_full_resolution;
	const uint32_t sample_phase = vary_sample_positions ? frame_index_ % kSamplePhaseCount : 0;

	ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, "Point light RSM");
	commands.transitionTexture(*samples_, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	commands.setRenderTarget(*samples_);
	commands.setPrimitiveTopology(EPrimitiveTopology::kTriangle);
	commands.setPipelineState(pipelines_.samples);
	for (uint32_t index = 0; index < source.light_count; ++index)
	{
		const uint32_t left = index * kSampleCount;
		commands.setViewport(static_cast<float>(left), 0.0f, static_cast<float>(kSampleCount), static_cast<float>(kSampleRows));
		commands.setScissorRect(left, 0, left + kSampleCount, kSampleRows);
		const PointReflectiveShadowMap& map = maps[index];
		const HistoryLight& light = source.lights[index];
		const PointRsmConstants constants = { light.light_position, light.radius, light.light_gain, light.near_plane, kSampleCount, sample_phase };
		commands.setDescriptorSet(0, { DescriptorResource::textureSRV(map.depth), DescriptorResource::textureSRV(map.reflectance),
			DescriptorResource::textureSRV(map.normal) });
		commands.setGraphicsRoot32BitConstants(1, sizeof(PointRsmConstants) / sizeof(uint32_t), &constants);
		commands.draw(3, 0);
	}
	commands.transitionTexture(*samples_, EResourceState::kRenderTarget, EResourceState::kShaderResource);

	commands.transitionTexture(inputs.depth, EResourceState::kDepthWrite, EResourceState::kShaderResource);
	const ITexture& result = drawIndirect(commands, camera, inputs, target, output, settings);
	commands.transitionTexture(inputs.depth, EResourceState::kShaderResource, EResourceState::kDepthWrite);
	render_device_.submitCommandList(commands);
	return result;
}


void PointReflectiveShadowMapPass::invalidateHistory()
{
	history_valid_ = false;
	frame_index_ = 0;
}


void PointReflectiveShadowMapPass::recordSubmission(FenceValue fence)
{
	last_use_ = fence;
	visibility_.recordSubmission(fence);
}


void PointReflectiveShadowMapPass::resize(uint32_t width, uint32_t height, FrameTargetResize& targets)
{
	if (indirect_lighting_)
	{
		allocateLighting(width, height, targets);
	}
	if (history_.front())
	{
		allocateHistory(width, height, history_divisor_, targets);
	}
}


PointReflectiveShadowMapPass::~PointReflectiveShadowMapPass()
{
	if (last_use_ != 0 && !render_device_.isDirectQueueComplete(last_use_))
	{
		render_device_.waitForDirectQueue(last_use_);
	}
	GpuResourceManager& resources = render_device_.getResourceManager();
	for (ITexture* texture : { samples_, indirect_lighting_, history_[0], history_[1], history_surfaces_[0], history_surfaces_[1] })
	{
		if (texture)
		{
			resources.releaseTexture(*texture);
		}
	}
}


PointReflectiveShadowMapPass::PointReflectiveShadowMapPass(IRenderDevice& render_device, const Pipelines& pipelines)
	: render_device_(render_device)
	, pipelines_(pipelines)
	, visibility_(render_device, pipelines.refit)
{}


bool PointReflectiveShadowMapPass::initTextures(uint32_t width, uint32_t height, bool needs_indirect_target, const RenderPassSettings& settings)
{
	const uint32_t divisor = static_cast<uint32_t>(settings.point_rsm_resolution);
	const bool resize_history = !settings.point_rsm_full_resolution && divisor != history_divisor_;
	if (samples_ && (!needs_indirect_target || indirect_lighting_) && !resize_history)
	{
		return true;
	}

	FrameTargetResize targets(render_device_.getResourceManager());
	if (!samples_)
	{
		ITexture::Desc desc = {};
		desc.width = kSampleCount * kMaxPointRsmLights;
		desc.height = kSampleRows;
		desc.format = kPointRsmSampleFormat;
		desc.render_target = true;
		targets.allocate(samples_, desc, "PointRsmSamples");
	}
	if (needs_indirect_target && !indirect_lighting_)
	{
		allocateLighting(width, height, targets);
	}
	if (resize_history)
	{
		allocateHistory(width, height, divisor, targets);
		if (history_.front() && last_use_ != 0 && !render_device_.isDirectQueueComplete(last_use_))
		{
			render_device_.waitForDirectQueue(last_use_);
		}
	}
	if (!targets.apply())
	{
		LOG_ERROR("Point light RSM", "Failed to allocate the reflective shadow map pass targets.");
		return false;
	}
	if (resize_history)
	{
		history_divisor_ = divisor;
		invalidateHistory();
	}
	return true;
}


void PointReflectiveShadowMapPass::allocateLighting(uint32_t width, uint32_t height, FrameTargetResize& targets)
{
	ITexture::Desc desc = {};
	desc.width = width;
	desc.height = height;
	desc.format = kSceneLightingFormat;
	desc.render_target = true;
	targets.allocate(indirect_lighting_, desc, "PointRsmIndirectLighting");
}


void PointReflectiveShadowMapPass::allocateHistory(uint32_t width, uint32_t height, uint32_t divisor, FrameTargetResize& targets)
{
	ITexture::Desc desc = {};
	desc.width = (width + divisor - 1) / divisor;
	desc.height = (height + divisor - 1) / divisor;
	desc.format = kSceneLightingFormat;
	desc.render_target = true;
	targets.allocate(history_[0], desc, "PointRsmHistory0");
	targets.allocate(history_[1], desc, "PointRsmHistory1");
	targets.allocate(history_surfaces_[0], desc, "PointRsmHistorySurface0");
	targets.allocate(history_surfaces_[1], desc, "PointRsmHistorySurface1");
}


const ITexture& PointReflectiveShadowMapPass::drawIndirect(ICommandList& commands, const scene::Camera& camera, const PointRsmInputs& inputs,
	ITexture& target, EPointRsmOutput output, const RenderPassSettings& settings)
{
	const DescriptorResource depth = DescriptorResource::textureSRV(&inputs.depth);
	const DescriptorResource normal = DescriptorResource::textureSRV(&inputs.normal);
	const DescriptorResource base_color = DescriptorResource::textureSRV(&inputs.base_color);
	const DescriptorResource material = DescriptorResource::textureSRV(&inputs.material);
	const DescriptorResource emissive = DescriptorResource::textureSRV(&inputs.emissive);
	const DescriptorResource specular = DescriptorResource::textureSRV(&inputs.specular);
	const DescriptorResource samples = DescriptorResource::textureSRV(samples_);
	const DescriptorResource nodes = DescriptorResource::bufferSRV(&visibility_.getNodes());
	const DescriptorResource triangles = DescriptorResource::bufferSRV(&visibility_.getTriangles());
	const DescriptorResource geometric_normal = DescriptorResource::textureSRV(&inputs.geometric_normal);
	const DescriptorResource blas = DescriptorResource::bufferSRV(&visibility_.getBlasNodes());
	const DescriptorResource instances = DescriptorResource::bufferSRV(&visibility_.getInstances());
	const math::Matrix4x4 inverse_view_projection = camera.buildInverseViewProjection(camera.getPosition());

	if (settings.point_rsm_full_resolution)
	{
		commands.transitionTexture(target, EResourceState::kShaderResource, EResourceState::kRenderTarget);
		commands.setRenderTarget(target);
		commands.setFullscreenViewport(target);
		commands.setPipelineState(output == EPointRsmOutput::kComposite ? pipelines_.composite_reference : pipelines_.gather_reference);
		commands.setDescriptorSet(0, {
			depth, normal, base_color, material, emissive, specular, samples, nodes, triangles, geometric_normal, blas, instances });
		const PointRsmReferenceConstants constants = { inverse_view_projection, kSampleCount * history_source_.light_count };
		commands.setGraphicsRoot32BitConstants(1, sizeof(PointRsmReferenceConstants) / sizeof(uint32_t), &constants);
		commands.draw(3, 0);
		commands.transitionTexture(target, EResourceState::kRenderTarget, EResourceState::kShaderResource);
		return target;
	}

	const uint32_t previous_index = history_index_;
	history_index_ = 1 - previous_index;
	ITexture& next_history = *history_[history_index_];
	ITexture& next_surface = *history_surfaces_[history_index_];
	commands.transitionTexture(next_history, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	commands.transitionTexture(next_surface, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	commands.setRenderTargets({ &next_history, &next_surface });
	commands.setFullscreenViewport(next_history);
	commands.setPipelineState(pipelines_.gather_temporal);
	commands.setDescriptorSet(0, { depth, normal, base_color, material, emissive, specular, samples, nodes, triangles, geometric_normal,
		DescriptorResource::textureSRV(&inputs.motion), DescriptorResource::textureSRV(history_[previous_index]),
		DescriptorResource::textureSRV(history_surfaces_[previous_index]), blas, instances });
	const PointRsmTemporalConstants constants = { inverse_view_projection, inputs.previous_view_projection, camera.getNearPlane(),
		camera.getFarPlane(), settings.point_rsm_temporal && history_valid_ ? 1u : 0u, frame_index_, history_source_.sample_count,
		history_source_.light_count, history_divisor_, static_cast<uint32_t>(history_source_.update_pattern), kSampleCount };
	commands.setGraphicsRoot32BitConstants(1, sizeof(PointRsmTemporalConstants) / sizeof(uint32_t), &constants);
	commands.draw(3, 0);
	commands.transitionTexture(next_history, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	commands.transitionTexture(next_surface, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	history_valid_ = settings.point_rsm_temporal;
	++frame_index_;
	if (output == EPointRsmOutput::kGather)
	{
		return next_history;
	}

	commands.transitionTexture(target, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	commands.setRenderTarget(target);
	commands.setFullscreenViewport(target);
	commands.setPipelineState(output == EPointRsmOutput::kComposite ? pipelines_.composite : pipelines_.resolve);
	commands.setDescriptorSet(0, { depth, normal, base_color, material, emissive, specular,
		DescriptorResource::textureSRV(&next_history), DescriptorResource::textureSRV(&next_surface) });
	const uint32_t sparse_sampling = history_source_.sample_count < 2 * history_source_.light_count ? 1u : 0u;
	const PointRsmResolveConstants resolve_constants = { constants.near_plane, constants.far_plane, history_divisor_, sparse_sampling };
	commands.setGraphicsRoot32BitConstants(1, sizeof(PointRsmResolveConstants) / sizeof(uint32_t), &resolve_constants);
	commands.draw(3, 0);
	commands.transitionTexture(target, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	return target;
}

}  // namespace render
