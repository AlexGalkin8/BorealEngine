#pragma once

#include "staticmeshdraw.hpp"

#include <engine/core/utility/utility.h>
#include <engine/render/interface/common.h>
#include <engine/render/renderer.h>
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
	std::array<PointReflectiveShadowMap, kMaxPointRsmLights> reflective_maps{};
	uint32_t reflective_map_count = 0;
#ifndef BOREAL_DEPLOY
	ERenderPassStatus status = ERenderPassStatus::kNoShadowLights;
#endif
};


class PointShadowPass : public utility::NonCopyable
{
public:
	static std::unique_ptr<PointShadowPass> create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager);

	PointShadowOutput execute(std::span<const scene::PointLight> lights, std::span<const uint32_t> light_order, const StaticMeshDrawList& draws,
		uint32_t shadow_budget, uint32_t reflective_budget);
	void recordSubmission(FenceValue fence);
	~PointShadowPass();

private:
	struct ReflectiveTargets
	{
		ITexture* color = nullptr;
		ITexture* normal = nullptr;
	};

private:
	PointShadowPass(IRenderDevice& render_device, const StaticMeshPipelines& depth_pipelines,
		const StaticMeshPipelines& masked_depth_pipelines, const StaticMeshPipelines& foliage_depth_pipelines,
		const StaticMeshPipelines& reflective_pipelines, const StaticMeshPipelines& reflective_foliage_pipelines);

	bool initReflectiveTargets(uint32_t slot);

private:
	IRenderDevice& render_device_;
	StaticMeshPipelines depth_pipelines_;
	StaticMeshPipelines masked_depth_pipelines_;
	StaticMeshPipelines foliage_depth_pipelines_;
	StaticMeshPipelines reflective_pipelines_;
	StaticMeshPipelines reflective_foliage_pipelines_;
	std::array<ITexture*, scene::kMaxPointShadowMaps> shadow_maps_{};
	std::array<ReflectiveTargets, kMaxPointRsmLights> reflective_targets_{};
	FenceValue last_use_ = 0;
};

}  // namespace render
