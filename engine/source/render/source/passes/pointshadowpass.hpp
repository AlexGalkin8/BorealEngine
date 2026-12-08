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


struct PointReflectiveShadowMap
{
	const scene::PointLight* light = nullptr;
	const ITexture* depth = nullptr;
	const ITexture* reflectance = nullptr;
	const ITexture* normal = nullptr;
	float near_plane = 0.0f;
};

struct PointShadowOutput
{
	PointShadowMaps maps{};
	PointReflectiveShadowMap reflective_map{};
};


class PointShadowPass
{
public:
	static std::unique_ptr<PointShadowPass> create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager);

	PointShadowOutput execute(std::span<const scene::PointLight> lights, const StaticMeshDrawList& draws, bool capture_reflective_map);
	~PointShadowPass();

private:
	PointShadowPass(IRenderDevice& render_device, const StaticMeshPipelines& depth_pipelines,
		const StaticMeshPipelines& masked_depth_pipelines, const StaticMeshPipelines& foliage_depth_pipelines,
		const StaticMeshPipelines& reflective_pipelines, const StaticMeshPipelines& reflective_foliage_pipelines);

	bool initReflectiveTargets();

private:
	IRenderDevice& render_device_;
	StaticMeshPipelines depth_pipelines_;
	StaticMeshPipelines masked_depth_pipelines_;
	StaticMeshPipelines foliage_depth_pipelines_;
	StaticMeshPipelines reflective_pipelines_;
	StaticMeshPipelines reflective_foliage_pipelines_;
	std::array<ITexture*, scene::kMaxPointLights> shadow_maps_{};
	ITexture* reflective_color_ = nullptr;
	ITexture* reflective_normal_ = nullptr;
};

}  // namespace render
