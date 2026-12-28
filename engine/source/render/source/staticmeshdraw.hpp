#pragma once

#include "../../../shaders/shared/culling.hlsli"
#include "../../../shaders/shared/geometry.hlsli"

#include "resourcecache.hpp"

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
static_assert(sizeof(MotionTransformConstants) == 17 * sizeof(uint32_t));


struct StaticMeshDraw;


// A contiguous slice of the original draw order. All slices share the
// same attachments. Only slice zero owns clears and the packed depth prefix.
struct MeshDrawSlice
{
	size_t index;
	size_t count;

	size_t begin(size_t size) const { return size * index / count; }
	size_t end(size_t size) const { return size * (index + 1) / count; }

	std::span<const StaticMeshDraw> select(std::span<const StaticMeshDraw> draws) const;
};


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
	StaticMeshDrawList decals;
	uint64_t decal_transform_revision = 0;
	bool allocation_failed = false;
};

struct StaticMeshPipelines
{
	IPipelineState& getPipeline(const StaticMeshDraw& draw) const;

	std::array<IPipelineState*, 4> variants{};
};


struct MeshWorldTransform
{
	MeshHandle mesh;
	math::Matrix4x4 world;
	size_t slot_index = 0;
	uint32_t node_index = UINT32_MAX;
	uint32_t draw_index = 0;
	bool translucent = false;
	bool decal = false;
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
GraphicsPipelineDesc makeStaticMeshPipelineDesc(const char* shader_name);
void configureGpuMeshConstants(GraphicsPipelineDesc& desc);
void configureIndirectMeshDraw(GraphicsPipelineDesc& desc);
void configureStaticMeshMaterialPipeline(GraphicsPipelineDesc& desc);
bool createStaticMeshPipelines(IPipelineStateManager& pipeline_state_manager, const GraphicsPipelineDesc& base_desc, StaticMeshPipelines& pipelines);
bool createMaskedDepthPipelines(IPipelineStateManager& pipeline_state_manager, const GraphicsPipelineDesc& opaque_desc,
	StaticMeshPipelines& pipelines, bool foliage = false, bool gpu_instances = false);
size_t getStaticMeshDepthVariant(const StaticMeshDraw& draw);
void drawStaticMeshDepth(ICommandList& commands, std::span<const StaticMeshDraw> draws, const math::Matrix4x4& view_projection,
	const StaticMeshPipelines& opaque_pipelines, const StaticMeshPipelines& masked_pipelines, const StaticMeshPipelines& foliage_pipelines,
	uint32_t skip_variants = 0, const MeshLodView* lod_view = nullptr);
#ifndef BOREAL_DEPLOY
enum class EEditorMeshPass
{
	kPicking,
	kSelection,
};

void drawEditorMeshes(ICommandList& commands, const StaticMeshDrawList& draws, const math::Matrix4x4& view_projection,
	const StaticMeshPipelines& pipelines, const MeshLodView& lod_view, EEditorMeshPass pass);
#endif
void drawStaticMeshGBuffer(ICommandList& commands, std::span<const StaticMeshDraw> draws, const math::Matrix4x4& view_projection,
	const StaticMeshPipelines& pipelines, const StaticMeshPipelines& foliage_pipelines, const MeshMotionFrame& motion_frame,
	const MeshLodView* lod_view = nullptr);
void drawGpuMeshInstances(ICommandList& commands, MeshDrawSlice slice, const GpuMeshCullingOutput& output, const math::Matrix4x4& view_projection,
	const StaticMeshPipelines& pipelines, const StaticMeshPipelines* masked_depth_pipelines,
	const StaticMeshPipelines* batched_gbuffer_pipelines = nullptr);
void drawTerrainGBuffer(ICommandList& commands, std::span<const StaticMeshDraw> draws, const math::Matrix4x4& view_projection,
	const StaticMeshPipelines& pipelines, const TerrainMeshes& layers);

void drawStaticMeshForward(ICommandList& commands, const StaticMeshDraw& draw, const math::Matrix4x4& view_projection,
	const ITexture& diffuse_irradiance);

}  // namespace render
