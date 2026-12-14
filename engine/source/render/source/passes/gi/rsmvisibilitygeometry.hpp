#pragma once

#include <engine/geometry/bvh.h>
#include <engine/math/aabb.h>
#include <engine/math/matrix.h>

#include <map>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>


namespace asset {
struct LoadedMeshData;
}

namespace scene {
class Scene;
class StaticMeshActor;
}


namespace render {

struct RsmBvhInstance
{
	math::Matrix4x4 world_to_local;
	uint32_t blas_root;
	uint32_t active;
};

struct RsmBvhTransformUpdate
{
	uint32_t leaf_index;
	uint32_t instance_index;
	math::Matrix4x4 world;
	math::Matrix4x4 world_to_local;
	math::Vector3 local_min;
	math::Vector3 local_max;
	uint32_t active;
};

static_assert(sizeof(RsmBvhInstance) == 72);
static_assert(sizeof(RsmBvhTransformUpdate) == 164);


class RsmVisibilityMeshCache
{
public:
	struct Mesh
	{
		uint32_t root = UINT32_MAX;
		math::AABB bounds;
	};

	std::optional<Mesh> findOrBuild(const asset::LoadedMeshData& mesh);
	std::optional<Mesh> append(const geometry::Bvh& bvh);

	std::vector<geometry::Bvh::Node> blas_nodes;
	std::vector<geometry::Bvh::TraceTriangle> triangles;

private:
	std::unordered_map<const asset::LoadedMeshData*, Mesh> meshes_;
};


struct RsmVisibilityGeometry
{
	struct InstanceSource
	{
		std::weak_ptr<const scene::StaticMeshActor> actor;
		size_t mesh_slot_index = 0;
		uint32_t leaf_index = UINT32_MAX;
		math::AABB local_bounds;
		math::Matrix4x4 world;
	};

	static std::optional<RsmVisibilityGeometry> build(const scene::Scene& scene, RsmVisibilityMeshCache& cache);
	static std::optional<RsmVisibilityGeometry> buildWorldFallback(const geometry::Bvh& bvh, RsmVisibilityMeshCache& cache);

	std::optional<RsmBvhTransformUpdate> makeTransformUpdate(uint32_t instance_index, const scene::StaticMeshActor& actor) const;

	std::vector<geometry::Bvh::Node> tlas_nodes;
	std::vector<RsmBvhInstance> instances;
	std::vector<InstanceSource> instance_sources;
	std::vector<uint32_t> node_parents;
	std::vector<uint32_t> node_depths;
	std::map<std::weak_ptr<const scene::StaticMeshActor>, std::vector<uint32_t>, std::owner_less<>> actor_instances;
};

}  // namespace render
