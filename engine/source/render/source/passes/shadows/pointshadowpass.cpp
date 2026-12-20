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
	ShadowDepthPipelines depth_pipelines;
	if (!createShadowDepthPipelines(pipeline_state_manager, kPointShadowMapFormat,
		render_device.getInfo().supports_unbounded_srv_tables, depth_pipelines))
	{
		return nullptr;
	}

	return std::unique_ptr<PointShadowPass>(new PointShadowPass(render_device, depth_pipelines));
}


PointShadowOutput PointShadowPass::execute(std::span<const scene::PointLight> lights, std::span<const uint32_t> light_order,
	const StaticMeshDrawList& draws, uint32_t shadow_budget, const ShadowDrawBatchView& batch)
{
	PointShadowOutput output;
	const uint32_t map_limit = std::min(shadow_budget, scene::kMaxPointShadowMaps);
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
		commands->setFullscreenViewport(*shadow_map);
		const math::Matrix4x4 projection = math::perspectiveFovLH(math::constants::kHalfPi, 1.0f, near_plane, light.radius);
		for (uint32_t face_index = 0; face_index < kCubeFaces.size(); ++face_index)
		{
			const CubeFace& face = kCubeFaces[face_index];
			const math::Matrix4x4 view = math::lookAtLH(light.position, light.position + face.direction, face.up);
			const math::Matrix4x4 view_projection = projection * view;
			commands->clearDepthStencil(*shadow_map, 1.0f, 0, face_index);
			commands->setDepthStencil(*shadow_map, face_index);
			drawShadowDepth(*commands, draws, view_projection, depth_pipelines_, batch);
		}
		commands->transitionTexture(*shadow_map, EResourceState::kDepthWrite, EResourceState::kShaderResource);
		output.maps[light_count++] = { &light, shadow_map, near_plane };
	}
	if (commands)
	{
		render_device_.submitCommandList(*commands);
		used_this_frame_ = true;
#ifndef BOREAL_DEPLOY
		output.status = ERenderPassStatus::kScheduled;
#endif
	}
	return output;
}


void PointShadowPass::recordSubmission(FenceValue fence)
{
	if (!used_this_frame_ || fence == 0)
	{
		return;
	}
	used_this_frame_ = false;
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
}


PointShadowPass::PointShadowPass(IRenderDevice& render_device, const ShadowDepthPipelines& depth_pipelines)
	: render_device_(render_device)
	, depth_pipelines_(depth_pipelines)
{}

}  // namespace render
