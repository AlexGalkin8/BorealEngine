#pragma once

#include <engine/math/matrix.h>

#include <vector>


namespace scene {
class Scene;
}  // namespace scene


namespace render {

class ICommandList;
class RenderMeshCache;
struct RenderMesh;


struct StaticMeshDraw
{
	const RenderMesh& mesh;
	math::Matrix4x4 world;
};

using StaticMeshDrawList = std::vector<StaticMeshDraw>;

StaticMeshDrawList buildStaticMeshDrawList(const scene::Scene& scene, RenderMeshCache& mesh_cache);
void drawStaticMeshDepth(ICommandList& commands, const StaticMeshDrawList& draws, const math::Matrix4x4& view_projection);
void drawStaticMeshGBuffer(ICommandList& commands, const StaticMeshDrawList& draws, const math::Matrix4x4& view_projection);

}  // namespace render
