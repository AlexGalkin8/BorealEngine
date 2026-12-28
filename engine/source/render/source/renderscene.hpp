#pragma once

#include "environmentlightingcache.hpp"
#include "rendermeshcache.hpp"
#include "staticmeshdraw.hpp"

#include <engine/scene/scene.h>

#include <memory>
#include <span>
#include <vector>


namespace render {

struct RenderSceneInputs
{
	const scene::Scene& scene;
	const math::Matrix4x4& previous_view_projection;
	bool gbuffer;
	bool reset_motion;
#ifndef BOREAL_DEPLOY
	bool editable_meshes = false;
	std::shared_ptr<scene::StaticMeshActor> isolated_actor;
	uint32_t isolated_node = UINT32_MAX;
	std::shared_ptr<scene::StaticMeshActor> placement_preview;
#endif
};


// Render-owned copy. The point array retains capacity across frames.
struct FrameLights
{
	scene::DirectionalLight sun;
	std::vector<scene::PointLight> points;
	float diffuse_ibl = 0.0f;
	uint32_t shadow_budget = 0;
	bool show_sun_disk = false;
};


// Draws, transforms and resources are borrowed until endFrame().
struct RenderSceneFrame
{
	const StaticMeshDrawLists& draws;
	MeshMotionFrame motion;
	const FrameLights& lights;
	TerrainMeshes terrain{};
	FoliageInstances foliage{};
	EnvironmentTextures environment{};
	const ITexture* specular_brdf_lut = nullptr;
	std::span<const StaticMeshTransformUpdate> transform_updates{};
	size_t opaque_mesh_count = 0;
	uint64_t snapshot_version = 0;
	uint64_t instance_version = 0;
	uint64_t ray_geometry_version = 0;
	uint64_t translucent_version = 0;
	bool isolated = false;
	bool reset_motion = false;
};


class RenderScene final
{
public:
	RenderScene(IRenderDevice& device, ITexture& white);
	RenderScene(const RenderScene&) = delete;
	RenderScene& operator=(const RenderScene&) = delete;

	FenceValue prepareResources(const scene::Scene& scene);
#ifndef BOREAL_DEPLOY
	ResourceCacheStats getResourceCacheStats() const { return mesh_cache_.getResourceCacheStats(); }
#endif
	std::shared_ptr<const scene::CpuAssetCache> snapshotCpuAssets() const { return mesh_cache_.snapshotCpuAssets(); }
	bool hasModelResources(const std::string& path) const;
	RenderSceneFrame prepare(const RenderSceneInputs& inputs);
	void endFrame(const RenderSceneFrame& frame, bool gbuffer, FenceValue fence);
	void invalidateMotionHistory();

private:
	void updateMeshDraws(const RenderSceneInputs& inputs, const std::shared_ptr<const scene::StaticMeshChanges>& changes,
		bool rebuild_meshes, RenderSceneFrame& frame);
	void appendTerrainAndFoliage(const scene::Scene& scene, const RenderSceneFrame& frame);

	IRenderDevice& device_;
	EnvironmentLightingCache environment_cache_;
	RenderMeshCache mesh_cache_;

	FrameLights lights_;
	StaticMeshDrawLists scene_mesh_draws_;
	ActorWorldTransforms scene_mesh_transforms_;
	std::weak_ptr<const scene::StaticMeshChanges> scene_mesh_changes_;
	uint64_t cached_scene_mesh_revision_ = 0;
	uint64_t mesh_snapshot_version_ = 0;
	uint64_t mesh_instance_version_ = 0;
	uint64_t ray_geometry_version_ = 0;
	uint64_t translucent_version_ = 0;
	uint32_t mesh_frame_index_ = 0;
	std::vector<StaticMeshTransformUpdate> mesh_transform_updates_;
	size_t opaque_mesh_count_ = 0;
	bool mesh_resources_changed_ = false;
	bool mesh_history_valid_ = false;
	FenceValue terrain_last_use_ = 0;
	FenceValue foliage_last_use_ = 0;
	bool rendered_terrain_last_frame_ = false;
	bool rendered_foliage_last_frame_ = false;
#ifndef BOREAL_DEPLOY
	std::weak_ptr<scene::StaticMeshActor> cached_placement_preview_;
	std::weak_ptr<scene::StaticMeshActor> cached_isolated_actor_;
	bool cached_editable_meshes_ = false;
	uint64_t cached_preview_revision_ = 0;
	uint32_t cached_isolated_node_ = UINT32_MAX;
#endif
};

}  // namespace render
