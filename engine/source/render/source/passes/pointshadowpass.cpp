#include "pointshadowpass.hpp"

#include "deferredrenderformats.hpp"
#include "interface/commandlist.h"
#include "interface/gpuresourcemanager.h"
#include "interface/renderdevice.h"
#include "interface/texture.h"
#include "pipelinestatemanager.hpp"

#include <engine/math/projection.h>

#include <algorithm>
#include <cmath>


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

	return std::unique_ptr<PointShadowPass>(new PointShadowPass(render_device, depth_pipelines, masked_depth_pipelines, foliage_depth_pipelines));
}


PointShadowMaps PointShadowPass::execute(std::span<const scene::PointLight> lights, const StaticMeshDrawList& draws)
{
	PointShadowMaps sampled_maps{};
	ICommandList* commands = nullptr;
	uint32_t light_count = 0;
	for (const scene::PointLight& light : lights)
	{
		if (light_count == scene::kMaxPointLights)
		{
			break;
		}
		if (!light.enabled || light.radius <= 0.0f || light.intensity <= 0.0f)
		{
			continue;
		}

		const uint32_t slot = light_count++;
		const float near_plane = std::min(kPointShadowNearPlane, light.radius * kPointShadowNearPlaneFraction);
		if (!light.casts_shadows || !std::isfinite(light.radius) || near_plane <= 0.0f)
		{
			continue;
		}

		ITexture*& shadow_map = shadow_maps_[slot];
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
				continue;
			}
			SET_RENDER_OBJECT_DEBUG_NAME(*shadow_map, "PointShadowCube {}", slot);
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
		for (uint32_t index = 0; index < kCubeFaces.size(); ++index)
		{
			const CubeFace& face = kCubeFaces[index];
			const math::Matrix4x4 view = math::lookAtLH(light.position, light.position + face.direction, face.up);
			commands->setDepthStencil(*shadow_map, index);
			commands->clearDepthStencil(*shadow_map, 1.0f, 0, index);
			drawStaticMeshDepth(*commands, draws, projection * view, depth_pipelines_, masked_depth_pipelines_, foliage_depth_pipelines_);
		}
		commands->transitionTexture(*shadow_map, EResourceState::kDepthWrite, EResourceState::kShaderResource);
		sampled_maps[slot] = { shadow_map, near_plane };
	}
	if (commands)
	{
		render_device_.submitCommandList(*commands);
	}
	return sampled_maps;
}


PointShadowPass::PointShadowPass(IRenderDevice& render_device, const StaticMeshPipelines& depth_pipelines,
	const StaticMeshPipelines& masked_depth_pipelines, const StaticMeshPipelines& foliage_depth_pipelines)
	: render_device_(render_device)
	, depth_pipelines_(depth_pipelines)
	, masked_depth_pipelines_(masked_depth_pipelines)
	, foliage_depth_pipelines_(foliage_depth_pipelines)
{}


}  // namespace render
