#pragma once

#include "raytracingpartition.hpp"
#include "raytracingmaterials.hpp"
#include "interface/raytracing.h"

#include <engine/math/aabb.h>
#include <engine/render/raytracing.h>

#include <optional>
#include <unordered_set>


namespace render {

struct RenderMesh;
struct StaticMeshDraw;

// CPU build inputs. Mesh references are borrowed from the current draw snapshot.
struct RayTracingGeometry
{
	struct Options
	{
		ERayTracingGeometryLod lod;
		const ITexture* white_texture;
		bool build_bvh;
		bool instanced;
		bool track_surface_offsets;
		// Use the local BLAS filter for both native builds and late material uploads.
		bool native_instances = false;
	};

	struct WideDraw
	{
		const RenderMesh* mesh;
		uint64_t vertex_id;
		uint64_t index_id;
		math::Matrix4x4 world;
		math::AABB world_bounds;
		bool mirrored;
		uint32_t instance;
		double min_kept_area_sq = 0;
		double max_rejected_area_sq = 0;

		bool canPreserveTopology(const math::Matrix4x4& next_world) const;
	};

	struct BlasBuild
	{
		const RenderMesh* mesh = nullptr;
		std::vector<math::Vector3> positions;
		std::vector<uint32_t> indices;
		size_t result_offset = 0;
		size_t result_size = 0;
	};

	static bool isValidInstanceTransform(const math::Matrix4x4& world);
	static std::optional<RayTracingGeometry> build(std::span<const StaticMeshDraw> draws, const Options& options,
		const std::unordered_set<uint64_t>& previous_moving_meshes);
	void appendClusters(const RayTracingPartition& partition);
	void prepareLocalPositions();

	std::vector<math::Vector3> vertices;
	RayTracingMaterials surfaces;
	std::vector<BlasBuild> blas_builds;
	std::vector<RayTracingInstance> instances;
	std::vector<size_t> instance_blas;
	std::vector<const RenderMesh*> wide_instances;
	std::vector<RayTracingInstanceHitRemap> hit_remap;
	std::vector<RayTracingStaticDraw> spatial_draws;
	std::vector<WideDraw> wide_draws;
	math::AABB bounds;
	std::unordered_set<uint64_t> moving_meshes;
};

}  // namespace render
