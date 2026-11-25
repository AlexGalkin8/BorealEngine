#pragma once

#include <engine/math/matrix.h>

#include <vector>


namespace scene {
class Scene;
}  // namespace scene


namespace render {

class ICommandList;
class IPipelineState;
class IPipelineStateManager;
struct GraphicsPipelineDesc;
class RenderMeshCache;
struct RenderMesh;


struct StaticMeshDraw
{
	const RenderMesh& mesh;
	math::Matrix4x4 world;
};

using StaticMeshDrawList = std::vector<StaticMeshDraw>;

StaticMeshDrawList buildStaticMeshDrawList(const scene::Scene& scene, RenderMeshCache& mesh_cache);
IPipelineState& createMaskedDepthPipeline(IPipelineStateManager& pipeline_state_manager, const GraphicsPipelineDesc& opaque_desc);
void drawStaticMeshDepth(ICommandList& commands, const StaticMeshDrawList& draws, const math::Matrix4x4& view_projection,
	IPipelineState& opaque_pipeline, IPipelineState& masked_pipeline);
void drawStaticMeshGBuffer(ICommandList& commands, const StaticMeshDrawList& draws, const math::Matrix4x4& view_projection);

}  // namespace render
