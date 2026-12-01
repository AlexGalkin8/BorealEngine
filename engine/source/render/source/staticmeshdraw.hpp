#pragma once

#include <engine/math/matrix.h>

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <vector>


namespace scene {
class Scene;
class StaticMeshActor;
}  // namespace scene


namespace render {

class ICommandList;
class IPipelineState;
class IPipelineStateManager;
class ITexture;
struct GraphicsPipelineDesc;
class RenderMeshCache;
struct RenderMesh;


struct MotionTransformConstants
{
	math::Matrix4x4 previous_world_view_projection{};
	uint32_t has_history = 0;
};

static_assert(sizeof(MotionTransformConstants) == 17 * sizeof(uint32_t));


struct StaticMeshDraw
{
	const RenderMesh& mesh;
	math::Matrix4x4 world;
	MotionTransformConstants motion;
	bool mirrored = false;
#ifndef BOREAL_DEPLOY
	size_t actor_index = 0;
	uint32_t node_index = UINT32_MAX;
#endif
};

using StaticMeshDrawList = std::vector<StaticMeshDraw>;

struct StaticMeshDrawLists
{
	StaticMeshDrawList opaque;
	StaticMeshDrawList translucent;
};

struct StaticMeshPipelines
{
	IPipelineState& getPipeline(const StaticMeshDraw& draw) const;

	std::array<IPipelineState*, 4> variants{};
};

using ActorWorldTransforms = std::map<std::weak_ptr<scene::StaticMeshActor>, math::Matrix4x4, std::owner_less<>>;

StaticMeshDrawLists buildStaticMeshDrawLists(const scene::Scene& scene, RenderMeshCache& mesh_cache, const ActorWorldTransforms& previous_transforms,
	const math::Matrix4x4& previous_view_projection, ActorWorldTransforms& current_transforms
#ifndef BOREAL_DEPLOY
	, const std::shared_ptr<scene::StaticMeshActor>& isolated_actor, uint32_t isolated_node
#endif
);
StaticMeshPipelines createStaticMeshPipelines(IPipelineStateManager& pipeline_state_manager, const GraphicsPipelineDesc& base_desc);
StaticMeshPipelines createMaskedDepthPipelines(IPipelineStateManager& pipeline_state_manager, const GraphicsPipelineDesc& opaque_desc);
void drawStaticMeshDepth(ICommandList& commands, const StaticMeshDrawList& draws, const math::Matrix4x4& view_projection,
	const StaticMeshPipelines& opaque_pipelines, const StaticMeshPipelines& masked_pipelines);
#ifndef BOREAL_DEPLOY
void drawStaticMeshIds(ICommandList& commands, const StaticMeshDrawList& draws, const math::Matrix4x4& view_projection,
	const StaticMeshPipelines& pipelines);
#endif
void drawStaticMeshGBuffer(ICommandList& commands, const StaticMeshDrawList& draws, const math::Matrix4x4& view_projection,
	const StaticMeshPipelines& pipelines);

void drawStaticMeshForward(ICommandList& commands, const StaticMeshDraw& draw, const math::Matrix4x4& view_projection,
	const ITexture& diffuse_irradiance);

}  // namespace render
