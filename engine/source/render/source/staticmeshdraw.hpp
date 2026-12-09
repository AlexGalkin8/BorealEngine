#pragma once

#include <engine/math/matrix.h>

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <vector>


namespace scene {
class Scene;
class StaticMeshActor;
}  // namespace scene


namespace render {

class ICommandList;
class IBuffer;
class IPipelineState;
class IPipelineStateManager;
class ITexture;
struct GraphicsPipelineDesc;
class RenderMeshCache;
struct RenderMesh;
struct TerrainMeshes;
struct FoliageInstances;
struct GpuMeshCullingOutput;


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
	const IBuffer* instance_buffer = nullptr;
	uint32_t instance_count = 0;
#ifndef BOREAL_DEPLOY
	static constexpr size_t kNoActor = SIZE_MAX;
	size_t actor_index = kNoActor;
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

struct GpuMeshInstancePipelines
{
	StaticMeshPipelines depth;
	StaticMeshPipelines masked_depth;
	StaticMeshPipelines gbuffer;
	StaticMeshPipelines gbuffer_depth_write;
};


using ActorWorldTransforms = std::map<std::weak_ptr<scene::StaticMeshActor>, math::Matrix4x4, std::owner_less<>>;

StaticMeshDrawLists buildStaticMeshDrawLists(const scene::Scene& scene, RenderMeshCache& mesh_cache, const ActorWorldTransforms& previous_transforms,
	const math::Matrix4x4& previous_view_projection, ActorWorldTransforms& current_transforms
#ifndef BOREAL_DEPLOY
	, const std::shared_ptr<scene::StaticMeshActor>& isolated_actor, uint32_t isolated_node,
	const std::shared_ptr<scene::StaticMeshActor>& placement_preview
#endif
);
void appendFoliageDraws(StaticMeshDrawList& draws, const scene::StaticMeshActor& model, RenderMeshCache& mesh_cache,
	const FoliageInstances& instances, const MotionTransformConstants& motion);
inline constexpr uint32_t kMeshMaterialTextureCount = 5;
void configureStaticMeshMaterialPipeline(GraphicsPipelineDesc& desc);
bool createStaticMeshPipelines(IPipelineStateManager& pipeline_state_manager, const GraphicsPipelineDesc& base_desc, StaticMeshPipelines& pipelines);
bool createMaskedDepthPipelines(IPipelineStateManager& pipeline_state_manager, const GraphicsPipelineDesc& opaque_desc,
	StaticMeshPipelines& pipelines, bool foliage = false, bool gpu_instances = false);
void drawStaticMeshDepth(ICommandList& commands, std::span<const StaticMeshDraw> draws, const math::Matrix4x4& view_projection,
	const StaticMeshPipelines& opaque_pipelines, const StaticMeshPipelines& masked_pipelines, const StaticMeshPipelines& foliage_pipelines);
#ifndef BOREAL_DEPLOY
void drawStaticMeshIds(ICommandList& commands, const StaticMeshDrawList& draws, const math::Matrix4x4& view_projection,
	const StaticMeshPipelines& pipelines);
#endif
void drawStaticMeshGBuffer(ICommandList& commands, std::span<const StaticMeshDraw> draws, const math::Matrix4x4& view_projection,
	const StaticMeshPipelines& pipelines, const StaticMeshPipelines& foliage_pipelines);
bool createGpuMeshInstancePipelines(IPipelineStateManager& pipeline_state_manager, const GraphicsPipelineDesc& depth_desc,
	const GraphicsPipelineDesc& gbuffer_desc, GpuMeshInstancePipelines& pipelines);
void drawGpuMeshInstances(ICommandList& commands, const GpuMeshCullingOutput& output, const math::Matrix4x4& view_projection,
	const StaticMeshPipelines& pipelines, const StaticMeshPipelines* masked_depth_pipelines = nullptr);
void drawTerrainGBuffer(ICommandList& commands, std::span<const StaticMeshDraw> draws, const math::Matrix4x4& view_projection,
	const StaticMeshPipelines& pipelines, const TerrainMeshes& layers);

void drawStaticMeshForward(ICommandList& commands, const StaticMeshDraw& draw, const math::Matrix4x4& view_projection,
	const ITexture& diffuse_irradiance);

}  // namespace render
