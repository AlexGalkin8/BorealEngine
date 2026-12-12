#include "pointshadowpass.hpp"

#include "deferredrenderformats.hpp"
#include "frametargetresize.hpp"
#include "interface/commandlist.h"
#include "interface/gpuresourcemanager.h"
#include "interface/renderdevice.h"
#include "interface/texture.h"
#include "pipelinestatemanager.hpp"

#include <engine/core/utility/log.h>
#include <engine/math/projection.h>

#include <algorithm>


namespace render {

namespace {

constexpr uint32_t kPointShadowMapSize = 512;
constexpr float kPointShadowNearPlane = 0.05f;
constexpr float kPointShadowNearPlaneFraction = 0.05f;

struct CubeFace
{
	math::Vector3 direction;
	math::Vector3 up;
};

// Use the Direct3D cube face order and lookup orientation.
constexpr std::array<CubeFace, 6> kCubeFaces = {{
	{ {  1.0f,  0.0f,  0.0f }, { 0.0f, 1.0f,  0.0f } },
	{ { -1.0f,  0.0f,  0.0f }, { 0.0f, 1.0f,  0.0f } },
	{ {  0.0f,  1.0f,  0.0f }, { 0.0f, 0.0f, -1.0f } },
	{ {  0.0f, -1.0f,  0.0f }, { 0.0f, 0.0f,  1.0f } },
	{ {  0.0f,  0.0f,  1.0f }, { 0.0f, 1.0f,  0.0f } },
	{ {  0.0f,  0.0f, -1.0f }, { 0.0f, 1.0f,  0.0f } }
}};

}  // namespace


std::unique_ptr<PointShadowPass> PointShadowPass::create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager)
{
	GraphicsPipelineDesc depth_desc = {};
	depth_desc.shader_state.shader_name = "directional_shadow_depth";
	depth_desc.shader_state.shader_stages = EGraphicsShaderStage::kVertex;
	depth_desc.input_layout_state.addAttribute(ESemanticType::kPosition, ETextureFormat::kRGB32_Float);
	depth_desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, 32, 0);
	depth_desc.output_merger_state.depth_stencil.format = kPointShadowMapFormat;
	StaticMeshPipelines depth_pipelines;
	StaticMeshPipelines masked_depth_pipelines;
	StaticMeshPipelines foliage_depth_pipelines;
	if (!createStaticMeshPipelines(pipeline_state_manager, depth_desc, depth_pipelines)
		|| !createMaskedDepthPipelines(pipeline_state_manager, depth_desc, masked_depth_pipelines)
		|| !createMaskedDepthPipelines(pipeline_state_manager, depth_desc, foliage_depth_pipelines, true))
	{
		return nullptr;
	}

	GraphicsPipelineDesc reflective_desc = depth_desc;
	reflective_desc.shader_state.shader_name = "point_rsm_capture";
	configureStaticMeshMaterialPipeline(reflective_desc);
	reflective_desc.output_merger_state.addRenderTarget(kPointRsmReflectanceFormat);
	reflective_desc.output_merger_state.addRenderTarget(kPointRsmNormalFormat);
	StaticMeshPipelines reflective_pipelines;
	StaticMeshPipelines reflective_foliage_pipelines;
	if (!createStaticMeshPipelines(pipeline_state_manager, reflective_desc, reflective_pipelines))
	{
		return nullptr;
	}
	reflective_desc.shader_state.addDefine(L"BOREAL_FOLIAGE", L"1");
	reflective_desc.resource_layout_state[1] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, kMeshMaterialTextureCount + 1 } });
	if (!createStaticMeshPipelines(pipeline_state_manager, reflective_desc, reflective_foliage_pipelines))
	{
		return nullptr;
	}

	return std::unique_ptr<PointShadowPass>(new PointShadowPass(render_device, depth_pipelines, masked_depth_pipelines,
		foliage_depth_pipelines, reflective_pipelines, reflective_foliage_pipelines));
}


PointShadowOutput PointShadowPass::execute(std::span<const scene::PointLight> lights, std::span<const uint32_t> light_order,
	const StaticMeshDrawList& draws, uint32_t shadow_budget, uint32_t reflective_budget)
{
	PointShadowOutput output;
	const uint32_t map_limit = std::min(shadow_budget, scene::kMaxPointShadowMaps);
	const uint32_t reflective_limit = std::min(reflective_budget, kMaxPointRsmLights);
#ifndef BOREAL_DEPLOY
	if (map_limit == 0)
	{
		output.status = ERenderPassStatus::kShadowBudgetZero;
	}
#endif
	ICommandList* commands = nullptr;
	uint32_t light_count = 0;
	for (uint32_t index : light_order)
	{
		if (light_count == map_limit)
		{
			break;
		}
		const scene::PointLight& light = lights[index];
		if (!light.casts_shadows)
		{
			continue;
		}
		const float near_plane = std::min(kPointShadowNearPlane, light.radius * kPointShadowNearPlaneFraction);
		if (near_plane <= 0.0f)
		{
			continue;
		}
		ITexture*& shadow_map = shadow_maps_[light_count];
		const bool reuse_shadow_map = shadow_map != nullptr;
		if (!reuse_shadow_map)
		{
			ITexture::Desc desc = {};
			desc.width = kPointShadowMapSize;
			desc.height = kPointShadowMapSize;
			desc.format = kPointShadowMapFormat;
			desc.cube = true;
			shadow_map = render_device_.getResourceManager().createTexture(desc);
			if (!shadow_map)
			{
#ifndef BOREAL_DEPLOY
				if (!commands)
				{
					output.status = ERenderPassStatus::kPreparationFailed;
				}
#endif
				break;
			}
			SET_RENDER_OBJECT_DEBUG_NAME(*shadow_map, "PointShadowCube {}", light_count);
		}

		if (!commands)
		{
			commands = &render_device_.acquireCommandList(ECommandListType::kDirect, "PointShadow");
		}
		if (reuse_shadow_map)
		{
			commands->transitionTexture(*shadow_map, EResourceState::kShaderResource, EResourceState::kDepthWrite);
		}
		const uint32_t reflective_slot = output.reflective_map_count;
		const ReflectiveTargets* targets = reflective_slot < reflective_limit && initReflectiveTargets(reflective_slot)
			? &reflective_targets_[reflective_slot] : nullptr;
		if (targets)
		{
			commands->transitionTexture(*targets->color, EResourceState::kShaderResource, EResourceState::kRenderTarget);
			commands->transitionTexture(*targets->normal, EResourceState::kShaderResource, EResourceState::kRenderTarget);
		}
		commands->setFullscreenViewport(*shadow_map);
		const math::Matrix4x4 projection = math::perspectiveFovLH(math::constants::kHalfPi, 1.0f, near_plane, light.radius);
		for (uint32_t face_index = 0; face_index < kCubeFaces.size(); ++face_index)
		{
			const CubeFace& face = kCubeFaces[face_index];
			const math::Matrix4x4 view = math::lookAtLH(light.position, light.position + face.direction, face.up);
			const math::Matrix4x4 view_projection = projection * view;
			commands->clearDepthStencil(*shadow_map, 1.0f, 0, face_index);
			if (targets)
			{
				commands->setRenderTargets({ targets->color, targets->normal }, shadow_map, face_index);
				commands->clearRenderTarget(*targets->color, 0.0f, 0.0f, 0.0f, 0.0f, face_index);
				commands->clearRenderTarget(*targets->normal, 0.0f, 0.0f, 0.0f, 0.0f, face_index);
				drawStaticMeshGBuffer(*commands, draws, view_projection, reflective_pipelines_, reflective_foliage_pipelines_,
					{ view_projection, 0, 0 });
			}
			else
			{
				commands->setDepthStencil(*shadow_map, face_index);
				drawStaticMeshDepth(*commands, draws, view_projection, depth_pipelines_, masked_depth_pipelines_, foliage_depth_pipelines_);
			}
		}
		commands->transitionTexture(*shadow_map, EResourceState::kDepthWrite, EResourceState::kShaderResource);
		if (targets)
		{
			commands->transitionTexture(*targets->color, EResourceState::kRenderTarget, EResourceState::kShaderResource);
			commands->transitionTexture(*targets->normal, EResourceState::kRenderTarget, EResourceState::kShaderResource);
			output.reflective_maps[output.reflective_map_count++] = { &light, shadow_map, targets->color, targets->normal, near_plane };
		}
		output.maps[light_count++] = { &light, shadow_map, near_plane };
	}
	if (commands)
	{
		render_device_.submitCommandList(*commands);
#ifndef BOREAL_DEPLOY
		output.status = ERenderPassStatus::kScheduled;
#endif
	}
	// Preserve the selected lights' sampling order when camera motion only swaps their distances.
	std::sort(output.reflective_maps.begin(), output.reflective_maps.begin() + output.reflective_map_count,
		[](const PointReflectiveShadowMap& a, const PointReflectiveShadowMap& b) { return a.light < b.light; });
	return output;
}


void PointShadowPass::recordSubmission(FenceValue fence)
{
	last_use_ = fence;
}


PointShadowPass::~PointShadowPass()
{
	if (last_use_ != 0 && !render_device_.isDirectQueueComplete(last_use_))
	{
		render_device_.waitForDirectQueue(last_use_);
	}
	GpuResourceManager& resources = render_device_.getResourceManager();
	for (ITexture* shadow_map : shadow_maps_)
	{
		if (shadow_map)
		{
			resources.releaseTexture(*shadow_map);
		}
	}
	for (const ReflectiveTargets& targets : reflective_targets_)
	{
		if (targets.color)
		{
			resources.releaseTexture(*targets.color);
			resources.releaseTexture(*targets.normal);
		}
	}
}


PointShadowPass::PointShadowPass(IRenderDevice& render_device, const StaticMeshPipelines& depth_pipelines,
	const StaticMeshPipelines& masked_depth_pipelines, const StaticMeshPipelines& foliage_depth_pipelines,
	const StaticMeshPipelines& reflective_pipelines, const StaticMeshPipelines& reflective_foliage_pipelines)
	: render_device_(render_device)
	, depth_pipelines_(depth_pipelines)
	, masked_depth_pipelines_(masked_depth_pipelines)
	, foliage_depth_pipelines_(foliage_depth_pipelines)
	, reflective_pipelines_(reflective_pipelines)
	, reflective_foliage_pipelines_(reflective_foliage_pipelines)
{}


bool PointShadowPass::initReflectiveTargets(uint32_t slot)
{
	ReflectiveTargets& capture = reflective_targets_[slot];
	if (capture.color)
	{
		return true;
	}

	FrameTargetResize targets(render_device_.getResourceManager());
	ITexture::Desc desc = {};
	desc.width = kPointShadowMapSize;
	desc.height = kPointShadowMapSize;
	desc.cube = true;
	desc.render_target = true;
	desc.format = kPointRsmReflectanceFormat;
	targets.allocate(capture.color, desc, "PointRsmReflectance");
	desc.format = kPointRsmNormalFormat;
	targets.allocate(capture.normal, desc, "PointRsmNormal");
	if (!targets.apply())
	{
		LOG_ERROR("PointShadow", "Failed to allocate the reflective shadow cubemaps.");
		return false;
	}
	SET_RENDER_OBJECT_DEBUG_NAME(*capture.color, "PointRsmReflectance {}", slot);
	SET_RENDER_OBJECT_DEBUG_NAME(*capture.normal, "PointRsmNormal {}", slot);
	return true;
}


}  // namespace render
