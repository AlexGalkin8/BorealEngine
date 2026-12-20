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
struct StaticMeshChanges;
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
	math::Matrix4x4 previous_world{};
	uint32_t transform_frame = 0;
	bool mirrored = false;
	const IBuffer* instance_buffer = nullptr;
	uint32_t instance_count = 0;
#ifndef BOREAL_DEPLOY
	static constexpr size_t kNoActor = SIZE_MAX;
	size_t actor_index = kNoActor;
	uint32_t node_index = UINT32_MAX;
#endif
	bool movable = false;
};

math::Vector3 getViewDepthAxis(const math::Matrix4x4& view);
std::vector<uint32_t> sortTranslucentDraws(std::span<const StaticMeshDraw> draws, const math::Vector3& view_forward);

using StaticMeshDrawList = std::vector<StaticMeshDraw>;

struct StaticMeshDrawLists
{
	StaticMeshDrawList opaque;
	StaticMeshDrawList translucent;
	bool allocation_failed = false;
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
	StaticMeshPipelines batched_gbuffer;
	StaticMeshPipelines batched_gbuffer_depth_write;
};


struct MeshWorldTransform
{
	const RenderMesh* mesh = nullptr;
	math::Matrix4x4 world;
	size_t slot_index = 0;
	uint32_t node_index = UINT32_MAX;
	uint32_t draw_index = 0;
	bool translucent = false;
};

using ActorWorldTransforms = std::map<std::weak_ptr<scene::StaticMeshActor>, std::vector<MeshWorldTransform>, std::owner_less<>>;

struct StaticMeshTransformUpdate
{
	uint32_t draw_index;
	bool translucent;
	math::Matrix4x4 world;
};

struct MeshMotionFrame
{
	const math::Matrix4x4& previous_view_projection;
	uint32_t frame_index;
	uint32_t history_valid;
};

struct MeshLodView
{
	math::Vector4 depth_row;
	float projection_scale;
	float near_plane;
};

float getMeshErrorScale(const math::Matrix4x4& world);

StaticMeshDrawLists buildStaticMeshDrawLists(const scene::Scene& scene, RenderMeshCache& mesh_cache, const ActorWorldTransforms& previous_transforms,
	uint32_t frame_index, ActorWorldTransforms& current_transforms
#ifndef BOREAL_DEPLOY
	, const std::shared_ptr<scene::StaticMeshActor>& isolated_actor, uint32_t isolated_node,
	const std::shared_ptr<scene::StaticMeshActor>& placement_preview
#endif
);
bool updateStaticMeshTransforms(const scene::StaticMeshChanges& changes, uint64_t previous_revision, uint32_t frame_index,
	ActorWorldTransforms& transforms, StaticMeshDrawLists& draws, std::vector<StaticMeshTransformUpdate>& updates);
void appendFoliageDraws(StaticMeshDrawList& draws, const scene::StaticMeshActor& model, RenderMeshCache& mesh_cache,
	const FoliageInstances& instances, const MotionTransformConstants& motion);
inline constexpr uint32_t kMeshMaterialTextureCount = 5;
void configureStaticMeshMaterialPipeline(GraphicsPipelineDesc& desc);
bool createStaticMeshPipelines(IPipelineStateManager& pipeline_state_manager, const GraphicsPipelineDesc& base_desc, StaticMeshPipelines& pipelines);
bool createMaskedDepthPipelines(IPipelineStateManager& pipeline_state_manager, const GraphicsPipelineDesc& opaque_desc,
	StaticMeshPipelines& pipelines, bool foliage = false, bool gpu_instances = false);
size_t getStaticMeshDepthVariant(const StaticMeshDraw& draw);
void drawStaticMeshDepth(ICommandList& commands, std::span<const StaticMeshDraw> draws, const math::Matrix4x4& view_projection,
	const StaticMeshPipelines& opaque_pipelines, const StaticMeshPipelines& masked_pipelines, const StaticMeshPipelines& foliage_pipelines,
	uint32_t skip_variants = 0, const MeshLodView* lod_view = nullptr);
#ifndef BOREAL_DEPLOY
void drawStaticMeshIds(ICommandList& commands, const StaticMeshDrawList& draws, const math::Matrix4x4& view_projection,
	const StaticMeshPipelines& pipelines, const MeshLodView& lod_view);
#endif
void drawStaticMeshGBuffer(ICommandList& commands, std::span<const StaticMeshDraw> draws, const math::Matrix4x4& view_projection,
	const StaticMeshPipelines& pipelines, const StaticMeshPipelines& foliage_pipelines, const MeshMotionFrame& motion_frame,
	const MeshLodView* lod_view = nullptr);
bool createGpuMeshInstancePipelines(IPipelineStateManager& pipeline_state_manager, const GraphicsPipelineDesc& depth_desc,
	const GraphicsPipelineDesc& gbuffer_desc, GpuMeshInstancePipelines& pipelines, bool supports_texture_tables);
void drawGpuMeshInstances(ICommandList& commands, const GpuMeshCullingOutput& output, const math::Matrix4x4& view_projection,
	const StaticMeshPipelines& pipelines, const StaticMeshPipelines* masked_depth_pipelines,
	const StaticMeshPipelines* batched_gbuffer_pipelines = nullptr);
void drawTerrainGBuffer(ICommandList& commands, std::span<const StaticMeshDraw> draws, const math::Matrix4x4& view_projection,
	const StaticMeshPipelines& pipelines, const TerrainMeshes& layers);

void drawStaticMeshForward(ICommandList& commands, const StaticMeshDraw& draw, const math::Matrix4x4& view_projection,
	const ITexture& diffuse_irradiance);

}  // namespace render
