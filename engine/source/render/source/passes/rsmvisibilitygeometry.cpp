#include "rsmvisibilitygeometry.hpp"

#include <engine/core/utility/assert.h>
#include <engine/scene/resourcemanager.h>
#include <engine/scene/scene.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <span>


namespace render {

namespace {

constexpr uint32_t kFirstTriangleMask = geometry::Bvh::kMaxTriangleCount - 1;

using Vector3d = math::detail::Vector<double, 3>;


bool isFinite(const math::Vector3& vector)
{
	return std::isfinite(vector.x) && std::isfinite(vector.y) && std::isfinite(vector.z);
}


std::optional<math::Matrix4x4> invertAffineTransform(const math::Matrix4x4& world)
{
	const Vector3d column_x(world.at(0, 0), world.at(1, 0), world.at(2, 0));
	const Vector3d column_y(world.at(0, 1), world.at(1, 1), world.at(2, 1));
	const Vector3d column_z(world.at(0, 2), world.at(1, 2), world.at(2, 2));
	const Vector3d translation(world.at(0, 3), world.at(1, 3), world.at(2, 3));
	const std::array<Vector3d, 3> cofactors{ column_y.cross(column_z), column_z.cross(column_x), column_x.cross(column_y) };
	const double determinant = column_x.dot(cofactors[0]);
	if (determinant == 0.0 || !std::isfinite(determinant))
	{
		return std::nullopt;
	}

	math::Matrix4x4 world_to_local = math::Matrix4x4::identity();
	const double inverse_determinant = 1.0 / determinant;
	constexpr double kMaxFloat = std::numeric_limits<float>::max();
	for (uint32_t row = 0; row < 3; ++row)
	{
		const Vector3d axis = cofactors[row] * inverse_determinant;
		const std::array<double, 4> elements{ axis.x, axis.y, axis.z, -axis.dot(translation) };
		for (uint32_t column = 0; column < 4; ++column)
		{
			if (!(std::abs(elements[column]) <= kMaxFloat))
			{
				return std::nullopt;
			}
			world_to_local.at(row, column) = static_cast<float>(elements[column]);
		}
	}
	return world_to_local;
}


math::AABB transformBounds(const math::AABB& local, const math::Matrix4x4& world)
{
	// Contributions of each local axis give the extrema of the transformed box.
	math::AABB result;
	for (uint32_t row = 0; row < 3; ++row)
	{
		result.min[row] = world.at(row, 3);
		result.max[row] = world.at(row, 3);
		for (uint32_t column = 0; column < 3; ++column)
		{
			const float low = world.at(row, column) * local.min[column];
			const float high = world.at(row, column) * local.max[column];
			result.min[row] += std::min(low, high);
			result.max[row] += std::max(low, high);
		}
	}
	return result;
}


struct TlasPrimitive
{
	math::AABB bounds;
	math::Vector3 center;
	uint32_t instance_index;
};


void appendTlasNodes(RsmVisibilityGeometry& geometry, std::span<TlasPrimitive> primitives, uint32_t parent, uint32_t depth)
{
	math::AABB bounds;
	math::AABB centers;
	for (const TlasPrimitive& primitive : primitives)
	{
		bounds.expand(primitive.bounds);
		centers.expand(primitive.center);
	}

	const uint32_t node_index = static_cast<uint32_t>(geometry.tlas_nodes.size());
	geometry.tlas_nodes.push_back({ bounds.min, 0, bounds.max, 0 });
	geometry.node_parents.push_back(parent);
	geometry.node_depths.push_back(depth);

	if (primitives.size() == 1)
	{
		const uint32_t instance_index = primitives.front().instance_index;
		geometry.tlas_nodes[node_index].triangle_info = instance_index + 1;
		geometry.instance_sources[instance_index].leaf_index = node_index;
	}
	else
	{
		const math::Vector3 extent = centers.size();
		const uint32_t horizontal_axis = extent.x < extent.z ? 2u : 0u;
		const uint32_t axis = extent[horizontal_axis] < extent.y ? 1u : horizontal_axis;
		const size_t middle = primitives.size() / 2;
		std::nth_element(primitives.begin(), primitives.begin() + middle, primitives.end(), [axis](const auto& a, const auto& b)
		{
			return a.center[axis] < b.center[axis];
		});
		appendTlasNodes(geometry, primitives.first(middle), node_index, depth + 1);
		appendTlasNodes(geometry, primitives.subspan(middle), node_index, depth + 1);
	}
	geometry.tlas_nodes[node_index].escape_index = static_cast<uint32_t>(geometry.tlas_nodes.size());
}

}  // namespace


std::optional<RsmVisibilityMeshCache::Mesh> RsmVisibilityMeshCache::findOrBuild(const asset::LoadedMeshData& mesh)
{
	const auto found = meshes_.find(&mesh);
	if (found != meshes_.end())
	{
		return found->second;
	}

	const size_t triangle_count = mesh.indices.size() / 3;
	ASSERT_MSG_RETURN(triangle_count <= geometry::Bvh::kMaxTriangleCount, std::nullopt, "RSM BLAS triangle count exceeds the packed node format");
	std::vector<geometry::Bvh::Triangle> source_triangles;
	source_triangles.reserve(triangle_count);
	const auto load_position = [&mesh](uint32_t index)
	{
		const float* position = mesh.vertices[index].position;
		return math::Vector3{ position[0], position[1], position[2] };
	};
	for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3)
	{
		const uint32_t a = mesh.indices[i];
		const uint32_t b = mesh.indices[i + 1];
		const uint32_t c = mesh.indices[i + 2];
		ASSERT_MSG_RETURN(a < mesh.vertices.size() && b < mesh.vertices.size() && c < mesh.vertices.size(), std::nullopt,
			"Invalid RSM BLAS triangle index");
		source_triangles.push_back({ load_position(a), load_position(b), load_position(c) });
	}

	const std::unique_ptr<geometry::Bvh> bvh = geometry::Bvh::create(source_triangles);
	if (!bvh)
	{
		return std::nullopt;
	}
	const std::optional<Mesh> local = append(*bvh);
	if (local)
	{
		meshes_.emplace(&mesh, *local);
	}
	return local;
}


std::optional<RsmVisibilityMeshCache::Mesh> RsmVisibilityMeshCache::append(const geometry::Bvh& bvh)
{
	const std::span<const geometry::Bvh::Node> nodes = bvh.getNodes();
	const std::span<const geometry::Bvh::TraceTriangle> mesh_triangles = bvh.getTriangles();
	if (nodes.empty())
	{
		return Mesh{};
	}

	ASSERT_MSG_RETURN(mesh_triangles.size() <= geometry::Bvh::kMaxTriangleCount - triangles.size() &&
		nodes.size() <= UINT32_MAX - blas_nodes.size(), std::nullopt, "Packed RSM BLAS storage exceeds its index limits");
	const uint32_t first_node = static_cast<uint32_t>(blas_nodes.size());
	const uint32_t first_triangle = static_cast<uint32_t>(triangles.size());
	blas_nodes.insert(blas_nodes.end(), nodes.begin(), nodes.end());
	triangles.insert(triangles.end(), mesh_triangles.begin(), mesh_triangles.end());
	for (size_t i = first_node; i < blas_nodes.size(); ++i)
	{
		geometry::Bvh::Node& node = blas_nodes[i];
		node.escape_index += first_node;
		if (node.triangle_info != 0)
		{
			const uint32_t triangle_offset = (node.triangle_info & kFirstTriangleMask) + first_triangle;
			node.triangle_info = (node.triangle_info & ~kFirstTriangleMask) | triangle_offset;
		}
	}
	return Mesh{ first_node, { nodes.front().bounds_min, nodes.front().bounds_max } };
}


std::optional<RsmVisibilityGeometry> RsmVisibilityGeometry::build(const scene::Scene& scene, RsmVisibilityMeshCache& cache)
{
	RsmVisibilityGeometry result;
	std::vector<TlasPrimitive> primitives;
	const scene::ResourceManager& resources = scene.getResourceManager();
	for (const std::shared_ptr<scene::StaticMeshActor>& actor : scene.getStaticMeshActors())
	{
		if (!actor || !actor->isVisible())
		{
			continue;
		}

		const math::Matrix4x4 actor_world = actor->getTransform().toMatrix4x4();
		const std::vector<scene::MeshSlot>& slots = actor->getMeshRenderer().getMeshSlots();
		for (size_t slot_index = 0; slot_index < slots.size(); ++slot_index)
		{
			const scene::MeshSlot& slot = slots[slot_index];
			const asset::LoadedMeshData* mesh = resources.findOpaqueMesh(slot.mesh);
			if (!mesh)
			{
				continue;
			}

			const std::optional<RsmVisibilityMeshCache::Mesh> local = cache.findOrBuild(*mesh);
			if (!local)
			{
				return std::nullopt;
			}
			if (local->root == UINT32_MAX)
			{
				continue;
			}

			const math::Matrix4x4 world = actor_world * slot.local_transform;
			const std::optional<math::Matrix4x4> inverse = invertAffineTransform(world);
			const math::AABB bounds = transformBounds(local->bounds, world);
			if (!inverse || !isFinite(bounds.min) || !isFinite(bounds.max))
			{
				return std::nullopt;
			}
			ASSERT_MSG_RETURN(result.instances.size() < UINT32_MAX / 2u, std::nullopt, "RSM TLAS exceeds its index limit");
			const uint32_t instance_index = static_cast<uint32_t>(result.instances.size());
			result.instances.push_back({ *inverse, local->root, 1 });
			result.instance_sources.push_back({ actor, slot_index, UINT32_MAX, local->bounds, world });
			result.actor_instances[actor].push_back(instance_index);
			primitives.push_back({ bounds, bounds.min * 0.5f + bounds.max * 0.5f, instance_index });
		}
	}

	if (!primitives.empty())
	{
		const size_t node_count = primitives.size() * 2 - 1;
		result.tlas_nodes.reserve(node_count);
		result.node_parents.reserve(node_count);
		result.node_depths.reserve(node_count);
		appendTlasNodes(result, primitives, UINT32_MAX, 0);
	}
	return result;
}


std::optional<RsmVisibilityGeometry> RsmVisibilityGeometry::buildWorldFallback(const geometry::Bvh& bvh, RsmVisibilityMeshCache& cache)
{
	const std::optional<RsmVisibilityMeshCache::Mesh> mesh = cache.append(bvh);
	if (!mesh)
	{
		return std::nullopt;
	}
	RsmVisibilityGeometry result;
	if (mesh->root != UINT32_MAX)
	{
		result.instances.push_back({ math::Matrix4x4::identity(), mesh->root, 1 });
		result.tlas_nodes.push_back({ mesh->bounds.min, 1, mesh->bounds.max, 1 });
		result.node_parents.push_back(UINT32_MAX);
		result.node_depths.push_back(0);
	}
	return result;
}


std::optional<RsmBvhTransformUpdate> RsmVisibilityGeometry::makeTransformUpdate(uint32_t instance_index, const scene::StaticMeshActor& actor) const
{
	ASSERT_MSG_RETURN(instance_index < instance_sources.size(), std::nullopt, "Invalid RSM BVH instance index");
	const InstanceSource& source = instance_sources[instance_index];
	const std::vector<scene::MeshSlot>& slots = actor.getMeshRenderer().getMeshSlots();
	ASSERT_MSG_RETURN(source.mesh_slot_index < slots.size() && source.leaf_index < tlas_nodes.size(), std::nullopt,
		"RSM BVH requires stable instance metadata for refitting");

	const math::Matrix4x4 world = actor.getTransform().toMatrix4x4() * slots[source.mesh_slot_index].local_transform;
	const std::optional<math::Matrix4x4> inverse = invertAffineTransform(world);
	const math::AABB world_bounds = transformBounds(source.local_bounds, world);
	if (!inverse || !isFinite(world_bounds.min) || !isFinite(world_bounds.max))
	{
		return std::nullopt;
	}
	return RsmBvhTransformUpdate{ source.leaf_index, instance_index, world, *inverse, source.local_bounds.min, source.local_bounds.max, 1 };
}

}  // namespace render
