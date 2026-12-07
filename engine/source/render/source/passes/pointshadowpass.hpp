#pragma once

#include "staticmeshdraw.hpp"

#include <engine/scene/scene.h>

#include <array>
#include <memory>
#include <span>


namespace render {

class IPipelineStateManager;
class IRenderDevice;
class ITexture;


struct PointShadowMap
{
	ITexture* texture = nullptr;
	float near_plane = 0.0f;
};

using PointShadowMaps = std::array<PointShadowMap, scene::kMaxPointLights>;


class PointShadowPass
{
public:
	static std::unique_ptr<PointShadowPass> create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager);

	PointShadowMaps execute(std::span<const scene::PointLight> lights, const StaticMeshDrawList& draws);

private:
	PointShadowPass(IRenderDevice& render_device, const StaticMeshPipelines& depth_pipelines,
		const StaticMeshPipelines& masked_depth_pipelines, const StaticMeshPipelines& foliage_depth_pipelines);

private:
	IRenderDevice& render_device_;
	StaticMeshPipelines depth_pipelines_;
	StaticMeshPipelines masked_depth_pipelines_;
	StaticMeshPipelines foliage_depth_pipelines_;
	std::array<ITexture*, scene::kMaxPointLights> shadow_maps_{};
};

}  // namespace render
