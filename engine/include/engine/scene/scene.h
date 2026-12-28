#pragma once

#include <engine/scene/actor.h>

#include <string>
#include <memory>
#include <vector>


namespace asset {
struct LoadedMeshData;
}

namespace geometry {
class Bvh;
}

namespace math {
struct Ray;
}

namespace platform {
class IInput;
}

namespace scene {
class Camera;
class ResourceManager;
class Terrain;
struct FoliageLayer;
}  // namespace scene


namespace scene
{

enum class EShadowFilter
{
	kPcf,
	kPcss,
	kUnfiltered,
};


inline constexpr float kMaxShadowLightAngularRadiusDegrees = 5.0f;


struct DirectionalLight
{
	math::Vector3 direction_to_light = { 0.36f, 0.48f, -0.8f };
	math::Vector3 color = { 1.0f, 1.0f, 1.0f };
	float intensity = 2.0f;
	bool enabled = true;
	bool use_lux = false;
	math::Vector3 shadow_center = { 0.0f, 0.0f, 0.0f };
	float shadow_width = 16.0f;
	float shadow_depth_bias = 0.0256f;
	float shadow_normal_bias = 0.018f;
	float cascade_shadow_distance = 0.0f;
	EShadowFilter shadow_filter = EShadowFilter::kPcss;
	float shadow_light_angular_radius_degrees = 1.0f;
};


inline constexpr uint32_t kMaxPointLights = 1024;
inline constexpr uint32_t kDefaultPointShadowMapBudget = 4;
inline constexpr uint32_t kMaxPointShadowMaps = 96;

struct FogSettings
{
	bool enabled = true;
	float density = 0.03f;
	float base_height = 0.0f;
	float height_falloff = 0.2f;
	math::Vector3 color = { 0.65f, 0.72f, 0.80f };
};


struct TerrainMaterial
{
	static constexpr float kMinTileSize = 0.25f;
	static constexpr float kMaxTileSize = 128.0f;

	std::string asset_path;
	float tile_size_meters = 4.0f;

	bool operator==(const TerrainMaterial&) const = default;
};


inline constexpr float kMinExposureEv = -8.0f;
inline constexpr float kMaxExposureEv = 8.0f;
inline constexpr float kMaxDiffuseIblIntensity = 4.0f;


struct StaticMeshRayHit
{
	double t;
	math::Vector2 barycentrics;
	std::shared_ptr<const StaticMeshActor> actor;
	size_t mesh_slot_index;
	uint32_t triangle_index;  // Index within the mesh slot.
};


struct TransformGroup
{
	asset::Guid id;
	std::string name;
	math::Transform world;
	asset::Guid parent_id;
};


class Scene
{
public:
	Scene(const std::string& name);
	~Scene();

	std::unique_ptr<Scene> clone(const platform::IInput& input) const;

	void draw();
	void update(double dt, bool update_camera = true);

	const std::string& getName() const { return name_; }
	ResourceManager& getResourceManager() { return *resource_manager_; }
	const ResourceManager& getResourceManager() const { return *resource_manager_; }
	std::weak_ptr<const ResourceManager> getResourceManagerLifetime() const { return resource_manager_; }

	Camera& getCamera();
	const Camera& getCamera() const;
	// A scene without an authored camera still has a camera for rendering and navigation.
	bool hasCamera() const { return has_camera_; }

	void setCamera(std::unique_ptr<Camera> camera);
	void setHasCamera(bool has_camera) { has_camera_ = has_camera; }

	const Terrain* getTerrain() const { return terrain_.get(); }
	const std::shared_ptr<const Terrain>& getTerrainSnapshot() const { return terrain_; }
	void setTerrain(std::shared_ptr<const Terrain> terrain);
	const TerrainMaterial& getTerrainMaterial() const { return terrain_material_; }
	bool setTerrainMaterial(TerrainMaterial material, bool allow_unavailable_asset = false);
	const TerrainMaterial& getTerrainCover() const { return terrain_cover_; }
	bool setTerrainCover(TerrainMaterial material, bool allow_unavailable_asset = false);
	const std::shared_ptr<const FoliageLayer>& getFoliage() const { return foliage_; }
	void setFoliage(std::shared_ptr<const FoliageLayer> foliage);

	const std::string& getEnvironmentPath() const { return environment_path_; }
	float getExposureEv() const { return exposure_ev_; }
	float getDiffuseIblIntensity() const { return diffuse_ibl_intensity_; }
	uint32_t getPointShadowMapBudget() const { return point_shadow_map_budget_; }
	bool showsSunDisk() const { return show_sun_disk_; }

	void setEnvironmentPath(const std::string& path) { environment_path_ = path; }
	void setExposureEv(float exposure_ev) { exposure_ev_ = exposure_ev; }
	void setDiffuseIblIntensity(float intensity) { diffuse_ibl_intensity_ = intensity; }
	void setPointShadowMapBudget(uint32_t budget);
	void setShowSunDisk(bool enabled) { show_sun_disk_ = enabled; }

	DirectionalLight& getDirectionalLight() { return directional_light_; }
	const DirectionalLight& getDirectionalLight() const { return directional_light_; }
	bool hasDirectionalLight() const { return has_directional_light_; }
	void setHasDirectionalLight(bool has_directional_light);

	// Snapshots are ordered with standalone objects first for editor selection.
	std::vector<PointLight> getPointLights() const;
	std::vector<AreaLight> getAreaLights() const;
	void collectPointLights(std::vector<PointLight>& output) const;
	bool insertLight(const PointLight& light, size_t index = SIZE_MAX);
	bool insertLight(const AreaLight& light, size_t index = SIZE_MAX);
	bool updateLight(const PointLight& light);
	bool updateLight(const AreaLight& light);
	bool removeLight(ObjectIdentity identity);
	Actor* findActor(asset::Guid id);
	const Actor* findActor(asset::Guid id) const;
	std::vector<PointLight> getStandalonePointLights() const;
	std::vector<AreaLight> getStandaloneAreaLights() const;

	FogSettings& getFog() { return fog_; }
	const FogSettings& getFog() const { return fog_; }
	bool hasFog() const { return has_fog_; }
	void setHasFog(bool has_fog) { has_fog_ = has_fog; }

	const std::vector<TransformGroup>& getGroups() const { return groups_; }
	const TransformGroup* findGroup(asset::Guid id) const;
	bool addGroup(const TransformGroup& group);
	bool removeEmptyGroup(asset::Guid id);
	bool renameGroup(asset::Guid id, const std::string& name);
	bool setParent(asset::Guid child, asset::Guid parent);
	math::Transform getLocalTransform(asset::Guid parent, const math::Transform& world) const;
	math::Transform getWorldTransform(asset::Guid parent, const math::Transform& local) const;
	bool setGroupTransform(asset::Guid id, const math::Transform& world);

	void addActor(const std::shared_ptr<Actor>& actor);
	void insertStaticMeshActor(const std::shared_ptr<StaticMeshActor>& actor, size_t index);
	void removeActor(const std::shared_ptr<Actor>& actor);

	const std::vector<std::shared_ptr<StaticMeshActor>>& getStaticMeshActors() const;
	std::shared_ptr<const uint64_t> getStaticMeshRevision() const { return { static_mesh_changes_, &static_mesh_changes_->revision }; }
	std::shared_ptr<const StaticMeshChanges> getStaticMeshChanges() const { return static_mesh_changes_; }

	// Resolve mesh handles for rendering and BVH queries after an actor or slot changes.
	void prepareStaticMeshResources() const;

	// Query on the scene thread. The immutable snapshot can be retained across scene edits.
	// Covers visible opaque mesh slots. Terrain and foliage have separate geometry.
	std::shared_ptr<const geometry::Bvh> getStaticMeshBvh() const;
	bool raycastAny(const math::Ray& ray, float min_t, float max_t) const;
	bool raycastClosest(const math::Ray& ray, float min_t, float max_t, StaticMeshRayHit& hit) const;

private:
	struct BvhSource
	{
		const asset::LoadedMeshData* mesh;
		math::Matrix4x4 world;
		size_t actor_index;
		size_t mesh_slot_index;

		bool operator==(const BvhSource&) const = default;
	};

private:
	bool setTerrainLayer(TerrainMaterial& layer, TerrainMaterial material, bool allow_unavailable_asset);
	void collectBvhSources() const;

private:
	const std::string name_;
	std::unique_ptr<Camera> camera_;
	bool has_camera_ = true;
	std::shared_ptr<ResourceManager> resource_manager_;
	std::shared_ptr<const Terrain> terrain_;
	TerrainMaterial terrain_material_;
	TerrainMaterial terrain_cover_;
	std::shared_ptr<const FoliageLayer> foliage_;
	std::string environment_path_;
	float exposure_ev_ = 0.0f;
	float diffuse_ibl_intensity_ = 1.0f;
	uint32_t point_shadow_map_budget_ = kDefaultPointShadowMapBudget;
	bool show_sun_disk_ = true;
	DirectionalLight directional_light_;
	bool has_directional_light_ = true;
	std::vector<TransformGroup> groups_;
	void trackLights(Actor& actor);
	void untrackLights(Actor& actor);
	void prepareLights() const;
	std::shared_ptr<bool> lights_dirty_ = std::make_shared<bool>(true);
	mutable std::vector<const PointLightComponent*> points_;
	mutable std::vector<const AreaLightComponent*> areas_;
	mutable size_t standalone_points_ = 0;
	mutable size_t standalone_areas_ = 0;
	template<class Light>
	bool insertStandaloneLight(const Light& light, size_t index);
	FogSettings fog_;
	bool has_fog_ = false;
	std::vector<std::shared_ptr<Actor>> actors_;
	std::vector<std::shared_ptr<StaticMeshActor>> static_mesh_actors_;
	std::shared_ptr<StaticMeshChanges> static_mesh_changes_ = std::make_shared<StaticMeshChanges>();
	mutable std::shared_ptr<const geometry::Bvh> static_mesh_bvh_;
	mutable uint64_t prepared_mesh_layout_revision_ = 0;
	mutable uint64_t bvh_mesh_revision_ = 0;
	mutable uint64_t bvh_geometry_revision_ = 0;
	mutable std::vector<BvhSource> bvh_sources_;
	mutable std::vector<BvhSource> pending_bvh_sources_;
	mutable std::vector<uint32_t> bvh_triangle_offsets_;
};

}  // namespace scene
