#pragma once

#include "interface/common.h"
#include "interface/commandlist.h"

#include <engine/math/aabb.h>
#include <engine/render/raytracestats.h>

#include <memory>
#include <span>
#include <unordered_set>
#include <vector>


namespace render {

class IRayTracing;
class RayTracingResources;
class IRayScheduling;
struct RayTracingSelection;
struct RayTracingSettings;
class IBuffer;
class IRenderDevice;
class ITexture;
class AdaptiveRaySampling;
struct StaticMeshDraw;

struct SharedRayRange
{
	IBuffer* rays = nullptr;
	IBuffer* hits = nullptr;
	uint32_t first_ray = 0;
	uint32_t ray_count = 0;

	explicit operator bool() const { return rays && hits && ray_count != 0; }
};

struct SharedPrimaryRays
{
	IBuffer* rays = nullptr;
	IBuffer* hits = nullptr;
	uint32_t first_ray = 0;
	uint32_t ray_count = 0;
	bool from_sky = false;
	SharedRayRange sun;
	SharedRayRange point;
	IBuffer* screen_hits = nullptr;
	AdaptiveRaySampling* adaptive_samples = nullptr;

	explicit operator bool() const { return rays && hits; }
};

struct PairedPrimaryRays
{
	SharedPrimaryRays diffuse;
	SharedPrimaryRays specular;

	explicit operator bool() const { return bool(diffuse) && bool(specular); }
	uint32_t rayCount() const { return diffuse.ray_count + specular.ray_count; }
};

struct RayTracingSceneGeometry
{
	IBuffer* bvh = nullptr;
	IBuffer* vertices = nullptr;
	IBuffer* triangles = nullptr;
	IBuffer* materials = nullptr;
	IBuffer* surface_vertices = nullptr;
	std::vector<DescriptorResource> textures;
	math::AABB bounds;
	float trace_distance = 0.0f;
	uint32_t vertex_count = 0;
	uint64_t version = 0;
	// Transform refits invalidate world-space caches but preserve screen-space reprojection.
	uint64_t history_version = 0;
};

// Owns the world-space triangle snapshot shared by ray tracing passes.
class RayTracingScene final
{
public:
	static std::unique_ptr<RayTracingScene> create(IRenderDevice& device, RayTracingSelection* selection = nullptr);
	~RayTracingScene();

	// The white texture opts into closest-hit shading. A nonzero snapshot identifies immutable draws, meshes and materials.
	// The geometry version changes on transform edits too. Callers without a snapshot always validate the triangle data.
	bool prepare(std::span<const StaticMeshDraw> draws, uint64_t version, ERayTracingGeometryLod lod,
		const ITexture* white_texture = nullptr, uint64_t mesh_snapshot = 0);
	void recordSubmission(FenceValue fence);
	void configure(const RayTracingSettings& settings);
	void setBvhMode(ERayTracingBvhMode mode, uint32_t cluster_triangles, uint32_t leaf_triangles);

	IRayTracing& tracer() const;
	const RayTracingSceneGeometry& geometry() const { return geometry_; }
#ifndef BOREAL_DEPLOY
	std::optional<BvhStats> getBvhStats() const;
#endif

private:
	RayTracingScene(IRenderDevice& device, std::unique_ptr<IRayTracing> tracer);
	void clearGeometry();
	bool updateTransforms(std::span<const StaticMeshDraw> draws, uint64_t version);
	bool build(std::span<const StaticMeshDraw> draws, uint64_t version, ERayTracingGeometryLod lod,
		const ITexture* white_texture, bool build_bvh, ERayTracingBvhMode mode);

	IRenderDevice& device_;
	std::unique_ptr<IRayTracing> tracer_;
	IRayScheduling* scheduling_;
	std::unique_ptr<RayTracingResources> resources_;
	RayTracingSceneGeometry geometry_;
	uint64_t source_version_ = 0;
	uint64_t mesh_snapshot_ = 0;
	bool empty_geometry_ = false;
	ERayTracingGeometryLod geometry_lod_{};
	ERayTracingBvhMode requested_mode_{};
	ERayTracingBvhMode previous_requested_mode_{};
	uint32_t requested_cluster_triangles_ = 0;
	uint32_t previous_cluster_triangles_ = 0;
	uint32_t requested_leaf_triangles_ = 1;
	uint32_t previous_leaf_triangles_ = 1;
	std::unordered_set<uint64_t> moving_meshes_;
#ifndef BOREAL_DEPLOY
	std::optional<BvhStats> bvh_stats_;
#endif
};

}  // namespace render
