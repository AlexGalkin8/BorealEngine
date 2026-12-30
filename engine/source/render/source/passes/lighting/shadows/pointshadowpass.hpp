#pragma once

#include "interface/gpuresourcemanager.h"
#include "shadowdrawbatch.hpp"
#include "rendergraph/resourcehandle.hpp"

#include <engine/core/utility/utility.h>
#include <engine/render/interface/common.h>
#include <engine/render/renderer.h>
#include <engine/scene/scene.h>

#include <array>
#include <memory>
#include <span>


namespace render {

class RenderGraph;
class IPipelineStateManager;
class IRenderDevice;


struct PointShadowMap
{
	// Dense shadow slots retain the original scene light index, independent of distance sorting.
	uint32_t light_index = scene::kMaxPointLights;
	float near_plane = 0.0f;
	ITexture* texture = nullptr;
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

	bool addPass(RenderGraph& graph, GraphValueHandle casters, std::span<const scene::PointLight> lights,
		std::span<const uint32_t> order, const StaticMeshDrawList& draws, uint32_t budget, const ShadowDrawBatchView& batch,
		PointShadowOutput& output, std::vector<GraphTextureHandle>& maps);

private:
	explicit PointShadowPass(const ShadowDepthPipelines& pipelines) : depth_pipelines_(pipelines) {}

	ShadowDepthPipelines depth_pipelines_;
};

}  // namespace render
