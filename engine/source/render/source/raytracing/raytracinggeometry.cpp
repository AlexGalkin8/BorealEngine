#include "raytracinggeometry.hpp"

#include "interface/buffer.h"
#include "rendermeshcache.hpp"
#include "staticmeshdraw.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numeric>
#include <unordered_map>


namespace render {

namespace {

std::span<const uint32_t> getRayTracingIndices(const RenderMesh& mesh, ERayTracingGeometryLod lod)
{
	if (mesh.source_lods)
	{
		// A mesh may lack a simplified level. Use the nearest available finer geometry.
		for (size_t level = std::min(static_cast<size_t>(lod), mesh.source_lods->size()); level > 0; --level)
		{
			const auto& indices = (*mesh.source_lods)[level - 1].indices;
			if (!indices.empty())
			{
				return indices;
			}
		}
	}
	return mesh.source_geometry->indices;
}

}  // namespace

bool RayTracingGeometry::isValidInstanceTransform(const math::Matrix4x4& world)
{
	const math::Vector3 x{ world.m00, world.m10, world.m20 };
	const math::Vector3 y{ world.m01, world.m11, world.m21 };
	const math::Vector3 z{ world.m02, world.m12, world.m22 };
	const float determinant = x.dot(y.cross(z));
	return std::isfinite(determinant) && std::abs(determinant) > 1e-12f;
}

std::optional<RayTracingGeometry> RayTracingGeometry::build(std::span<const StaticMeshDraw> draws, const Options& options,
	const std::unordered_set<uint64_t>& previous_moving_meshes)
{
	RayTracingGeometry result;
	std::unordered_map<const RenderMesh*, size_t> instance_counts;
	size_t triangle_count = 0;
	for (const StaticMeshDraw& draw : draws)
	{
		if (draw.mesh.hasRayTracingGeometry())
		{
			if (options.instanced)
			{
				++instance_counts[&draw.mesh];
			}
			if (options.build_bvh && !draw.movable && draw.mesh.vertex_buffer)
			{
				const uint64_t id = draw.mesh.vertex_buffer->getID();
				if (previous_moving_meshes.contains(id) || (draw.motion.has_history && draw.previous_world != draw.world))
				{
					result.moving_meshes.insert(id);
				}
			}
			const size_t mesh_triangle_count = getRayTracingIndices(draw.mesh, options.lod).size() / 3;
			if (mesh_triangle_count > UINT32_MAX / 3 - triangle_count)
			{
				return std::nullopt;
			}
			triangle_count += mesh_triangle_count;
		}
	}
	std::unordered_map<const RenderMesh*, size_t> mesh_blas;
	result.vertices.reserve(triangle_count * 3);
	std::optional<RayTracingMaterials::Builder> surfaces;
	if (options.white_texture)
	{
		surfaces.emplace(result.surfaces, *options.white_texture, triangle_count, draws.size(), options.track_surface_offsets);
	}
	for (const StaticMeshDraw& draw : draws)
	{
		if (!draw.mesh.hasRayTracingGeometry())
		{
			continue;
		}
		const auto& mesh = *draw.mesh.source_geometry;
		const auto mesh_indices = getRayTracingIndices(draw.mesh, options.lod);
		const uint64_t vertex_id = draw.mesh.vertex_buffer ? draw.mesh.vertex_buffer->getID() : 0;
		const uint64_t index_id = draw.mesh.index_buffer ? draw.mesh.index_buffer->getID() : 0;
		// Retain local geometry before the first movement. Unmarked meshes can still be promoted on demand.
		const bool mesh_instance = options.instanced &&
			(draw.movable || instance_counts.at(&draw.mesh) > 1 || result.moving_meshes.contains(vertex_id));
		const uint32_t first_triangle = static_cast<uint32_t>(result.vertices.size() / 3);
		std::vector<uint32_t> local_indices;
		if (mesh_instance)
		{
			if (!isValidInstanceTransform(draw.world))
			{
				return std::nullopt;
			}
			local_indices.reserve(mesh_indices.size());
		}
		if (surfaces && !surfaces->beginDraw(draw))
		{
			return std::nullopt;
		}
		math::AABB draw_bounds;
		for (size_t i = 0; i + 2 < mesh_indices.size(); i += 3)
		{
			std::array<math::Vector3, 3> world_vertices;
			std::array<uint32_t, 3> indices;
			for (uint32_t corner = 0; corner < 3; ++corner)
			{
				const uint32_t order = draw.mirrored && corner != 0 ? 3 - corner : corner;
				const uint32_t index = mesh_indices[i + order];
				if (index >= mesh.vertices.size())
				{
					return std::nullopt;
				}
				const float* position = mesh.vertices[index].position;
				const math::Vector4 world = draw.world * math::Vector4{ position[0], position[1], position[2], 1.0f };
				const math::Vector3 point{ world.x, world.y, world.z };
				if (!std::isfinite(point.x) || !std::isfinite(point.y) || !std::isfinite(point.z))
				{
					return std::nullopt;
				}
				world_vertices[corner] = point;
				indices[corner] = index;
			}
			const float area_squared = (world_vertices[1] - world_vertices[0]).cross(world_vertices[2] - world_vertices[0]).lengthSq();
			if (!std::isfinite(area_squared) || area_squared <= 1e-20f)
			{
				continue;
			}
			for (const auto& point : world_vertices)
			{
				result.vertices.push_back(point);
				draw_bounds.expand(point);
			}
			if (surfaces)
			{
				surfaces->appendTriangle(indices);
			}
			if (mesh_instance)
			{
				local_indices.insert(local_indices.end(), mesh_indices.begin() + i, mesh_indices.begin() + i + 3);
			}
		}
		if (draw_bounds.isValid())
		{
			result.bounds.expand(draw_bounds);
		}
		if (options.instanced)
		{
			const uint32_t instance = local_indices.empty() ? UINT32_MAX : static_cast<uint32_t>(result.instances.size());
			result.wide_draws.push_back({ &draw.mesh, vertex_id, index_id, draw.world, draw_bounds, draw.mirrored, instance });
		}
		if (mesh_instance && !local_indices.empty())
		{
			const auto [entry, inserted] = mesh_blas.try_emplace(&draw.mesh, result.blas_builds.size());
			if (inserted)
			{
				auto& blas = result.blas_builds.emplace_back();
				blas.mesh = &draw.mesh;
				blas.indices = std::move(local_indices);
			}
			else if (result.blas_builds[entry->second].indices != local_indices)
			{
				// Degenerate triangles can depend on the instance transform.
				return std::nullopt;
			}
			result.instances.push_back({ nullptr, draw.world });
			result.instance_blas.push_back(entry->second);
			result.wide_instances.push_back(&draw.mesh);
			result.hit_remap.push_back({ first_triangle, static_cast<uint32_t>(result.vertices.size() / 3) - first_triangle, draw.mirrored ? 1u : 0u });
		}
		else if (options.instanced && result.vertices.size() / 3 > first_triangle)
		{
			result.spatial_draws.push_back({ vertex_id, index_id, draw.world, first_triangle,
				static_cast<uint32_t>(result.vertices.size() / 3) - first_triangle });
		}
	}
	return result;
}


void RayTracingGeometry::appendClusters(const RayTracingPartition& partition)
{
	for (const auto& cluster : partition.clusters)
	{
		auto& blas = blas_builds.emplace_back();
		blas.positions.reserve(size_t{ cluster.primitive_count } * 3);
		for (uint32_t j = 0; j < cluster.primitive_count; ++j)
		{
			const size_t vertex = size_t{ partition.primitive_ids[cluster.first_primitive + j] } * 3;
			blas.positions.insert(blas.positions.end(), vertices.begin() + vertex, vertices.begin() + vertex + 3);
		}
		blas.indices.resize(blas.positions.size());
		std::iota(blas.indices.begin(), blas.indices.end(), 0u);
		instances.push_back({ nullptr, math::Matrix4x4::identity() });
		instance_blas.push_back(blas_builds.size() - 1);
		hit_remap.push_back({ cluster.first_primitive, cluster.primitive_count, 0, 1 });
	}
}


void RayTracingGeometry::prepareLocalPositions()
{
	for (auto& blas : blas_builds)
	{
		if (blas.mesh && blas.positions.empty())
		{
			const auto& mesh_vertices = blas.mesh->source_geometry->vertices;
			blas.positions.reserve(mesh_vertices.size());
			for (const auto& vertex : mesh_vertices)
			{
				blas.positions.push_back({ vertex.position[0], vertex.position[1], vertex.position[2] });
			}
		}
	}
}

}  // namespace render
