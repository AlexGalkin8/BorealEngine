#pragma once

#include "staticmeshdraw.hpp"

#include <engine/render/interface/common.h>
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
	const scene::PointLight* light = nullptr;
	ITexture* texture = nullptr;
	float near_plane = 0.0f;
};

using PointShadowMaps = std::array<PointShadowMap, scene::kMaxPointShadowMaps>;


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

	PointShadowOutput execute(std::span<const scene::PointLight> lights, const StaticMeshDrawList& draws, uint32_t budget,
		bool capture_reflective_map);
	void recordSubmission(FenceValue fence);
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
	std::array<ITexture*, scene::kMaxPointShadowMaps> shadow_maps_{};
	FenceValue last_use_ = 0;
	ITexture* reflective_color_ = nullptr;
	ITexture* reflective_normal_ = nullptr;
};

}  // namespace render
