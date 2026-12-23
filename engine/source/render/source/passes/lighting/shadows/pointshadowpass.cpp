#include "pointshadowpass.hpp"

#include "deferredrenderformats.hpp"
#include "rendergraph/rendergraph.hpp"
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

	return std::unique_ptr<PointShadowPass>(new PointShadowPass(depth_pipelines));
}


bool PointShadowPass::addPass(RenderGraph& graph, GraphValueHandle casters, std::span<const scene::PointLight> lights,
	std::span<const uint32_t> order, const StaticMeshDrawList& draws, uint32_t budget, const ShadowDrawBatchView& batch,
	PointShadowOutput& output, std::vector<GraphTextureHandle>& maps)
{
	const uint32_t limit = std::min(budget, scene::kMaxPointShadowMaps);
#ifndef BOREAL_DEPLOY
	if (!limit) output.status = ERenderPassStatus::kShadowBudgetZero;
#endif
	ITexture::Desc desc{};
	desc.width = kPointShadowMapSize;
	desc.height = kPointShadowMapSize;
	desc.format = kPointShadowMapFormat;
	desc.cube = true;
	for (uint32_t index : order)
	{
		if (maps.size() == limit) break;
		const auto& light = lights[index];
		const float near_plane = std::min(kPointShadowNearPlane, light.radius * kPointShadowNearPlaneFraction);
		if (!light.casts_shadows || near_plane <= 0.0f) continue;
		output.maps[maps.size()] = { &light, nullptr, near_plane };
		maps.push_back(graph.createTexture("PointShadowCube", desc, EGpuMemoryGroup::kShadows));
	}
	if (maps.empty()) return true;

	// Keep small light sets on one list. Each range owns whole cubes, reads
	// the same immutable draw batch and writes distinct output entries.
	const size_t ranges = std::clamp<size_t>(maps.size() / 8, 1, 4);
	for (size_t range = 0; range < ranges; ++range)
	{
		const size_t begin = maps.size() * range / ranges;
		const size_t end = maps.size() * (range + 1) / ranges;
		if (!graph.addPass("PointShadow", [&](RenderGraphBuilder& builder)
		{
			builder.allowParallelRecording();
			builder.read(casters);
			for (size_t i = begin; i < end; ++i) builder.write(maps[i], EResourceState::kDepthWrite);
		}, [this, begin, end, &maps, &output, &draws, &batch](RenderGraphContext& context)
		{
			auto& commands = context.commands;
			for (size_t i = begin; i < end; ++i)
			{
				auto& entry = output.maps[i];
				auto& shadow_map = context.getTexture(maps[i]);
				entry.texture = &shadow_map;
				SET_RENDER_OBJECT_DEBUG_NAME(shadow_map, "PointShadowCube {}", i);
				const auto& light = *entry.light;
				commands.setFullscreenViewport(shadow_map);
				const auto projection = math::perspectiveFovLH(math::constants::kHalfPi, 1.0f, entry.near_plane, light.radius);
				for (uint32_t face_index = 0; face_index < kCubeFaces.size(); ++face_index)
				{
					const CubeFace& face = kCubeFaces[face_index];
					const auto view = math::lookAtLH(light.position, light.position + face.direction, face.up);
					commands.clearDepthStencil(shadow_map, 1.0f, 0, face_index);
					commands.setDepthStencil(shadow_map, face_index);
					drawShadowDepth(commands, draws, projection * view, depth_pipelines_, batch);
				}
			}
#ifndef BOREAL_DEPLOY
			if (begin == 0) output.status = ERenderPassStatus::kScheduled;
#endif
		})) return false;
	}
	return true;
}

}  // namespace render
