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


PointShadowOutput PointShadowPass::execute(std::span<const scene::PointLight> lights, const StaticMeshDrawList& draws, uint32_t budget,
	bool capture_reflective_map)
{
	PointShadowOutput output;
	ICommandList* commands = nullptr;
	uint32_t light_count = 0;
	const uint32_t map_limit = std::min(budget, scene::kMaxPointShadowMaps);
	for (const scene::PointLight& light : lights)
	{
		if (light_count == map_limit)
		{
			break;
		}
		if (!light.enabled || !light.casts_shadows || light.radius <= 0.0f || light.intensity <= 0.0f || !std::isfinite(light.radius))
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
		const bool capture = capture_reflective_map && !output.reflective_map.light && initReflectiveTargets();
		if (capture)
		{
			commands->transitionTexture(*reflective_color_, EResourceState::kShaderResource, EResourceState::kRenderTarget);
			commands->transitionTexture(*reflective_normal_, EResourceState::kShaderResource, EResourceState::kRenderTarget);
		}
		commands->setFullscreenViewport(*shadow_map);
		const math::Matrix4x4 projection = math::perspectiveFovLH(math::constants::kHalfPi, 1.0f, near_plane, light.radius);
		for (uint32_t index = 0; index < kCubeFaces.size(); ++index)
		{
			const CubeFace& face = kCubeFaces[index];
			const math::Matrix4x4 view = math::lookAtLH(light.position, light.position + face.direction, face.up);
			commands->clearDepthStencil(*shadow_map, 1.0f, 0, index);
			if (capture)
			{
				commands->setRenderTargets({ reflective_color_, reflective_normal_ }, shadow_map, index);
				commands->clearRenderTarget(*reflective_color_, 0.0f, 0.0f, 0.0f, 0.0f, index);
				commands->clearRenderTarget(*reflective_normal_, 0.0f, 0.0f, 0.0f, 0.0f, index);
				drawStaticMeshGBuffer(*commands, draws, projection * view, reflective_pipelines_, reflective_foliage_pipelines_);
			}
			else
			{
				commands->setDepthStencil(*shadow_map, index);
				drawStaticMeshDepth(*commands, draws, projection * view, depth_pipelines_, masked_depth_pipelines_, foliage_depth_pipelines_);
			}
		}
		commands->transitionTexture(*shadow_map, EResourceState::kDepthWrite, EResourceState::kShaderResource);
		if (capture)
		{
			commands->transitionTexture(*reflective_color_, EResourceState::kRenderTarget, EResourceState::kShaderResource);
			commands->transitionTexture(*reflective_normal_, EResourceState::kRenderTarget, EResourceState::kShaderResource);
			output.reflective_map = { &light, shadow_map, reflective_color_, reflective_normal_, near_plane };
		}
		output.maps[light_count++] = { &light, shadow_map, near_plane };
	}
	if (commands)
	{
		render_device_.submitCommandList(*commands);
	}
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
	if (reflective_color_)
	{
		resources.releaseTexture(*reflective_color_);
		resources.releaseTexture(*reflective_normal_);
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


bool PointShadowPass::initReflectiveTargets()
{
	if (reflective_color_)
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
	targets.allocate(reflective_color_, desc, "PointRsmReflectance");
	desc.format = kPointRsmNormalFormat;
	targets.allocate(reflective_normal_, desc, "PointRsmNormal");
	if (!targets.apply())
	{
		LOG_ERROR("PointShadow", "Failed to allocate the reflective shadow cubemaps.");
		return false;
	}
	return true;
}


}  // namespace render
