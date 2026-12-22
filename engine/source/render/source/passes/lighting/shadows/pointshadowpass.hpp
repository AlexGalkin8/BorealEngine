#pragma once

#include "interface/gpuresourcemanager.h"
#include "shadowdrawbatch.hpp"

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


struct PointShadowMap
{
	const scene::PointLight* light = nullptr;
	ITexture* texture = nullptr;
	float near_plane = 0.0f;
};

using PointShadowMaps = std::array<PointShadowMap, scene::kMaxPointShadowMaps>;


struct PointShadowOutput
{
	PointShadowMaps maps{};
#ifndef BOREAL_DEPLOY
	ERenderPassStatus status = ERenderPassStatus::kNoShadowLights;
#endif
};


class PointShadowPass : public utility::NonCopyable
{
public:
	static std::unique_ptr<PointShadowPass> create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager);

	PointShadowOutput execute(std::span<const scene::PointLight> lights, std::span<const uint32_t> light_order, const StaticMeshDrawList& draws,
		uint32_t shadow_budget, const ShadowDrawBatchView& batch);
	void recordSubmission(FenceValue fence);
	~PointShadowPass();

private:
	PointShadowPass(IRenderDevice& render_device, const ShadowDepthPipelines& depth_pipelines);

private:
	IRenderDevice& render_device_;
	ShadowDepthPipelines depth_pipelines_;
	std::array<UniqueTexture, scene::kMaxPointShadowMaps> shadow_maps_;
	FenceValue last_use_ = 0;
	bool used_this_frame_ = false;
};

}  // namespace render
