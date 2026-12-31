#include "raytracinggeometry.hpp"

#include "interface/buffer.h"
#include "rendermeshcache.hpp"
#include "staticmeshdraw.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numeric>
#include <unordered_map>


namespace render {

namespace {

constexpr float kMinAreaSquared = 1e-20f;

struct InstanceAxes
{
	explicit InstanceAxes(const math::Matrix4x4& world)
		: x{ world.m00, world.m10, world.m20 }
		, y{ world.m01, world.m11, world.m21 }
		, z{ world.m02, world.m12, world.m22 }
	{
	}

	float determinant() const { return x.dot(y.cross(z)); }

	bool operator==(const InstanceAxes&) const = default;

	// Triangle cross products transform by C = det(M) * inverse(transpose(M)).
	// Frobenius norms of C and its inverse bound area changes without revisiting mesh vertices.
	double maxAreaScaleSquared() const { return y.cross(z).lengthSq() + z.cross(x).lengthSq() + x.cross(y).lengthSq(); }
	double minAreaScaleSquared() const
	{
		const double det = determinant();
		return det * det / (x.lengthSq() + y.lengthSq() + z.lengthSq());
	}

	math::Vector3 x, y, z;
};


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


bool RayTracingGeometry::WideDraw::canPreserveTopology(const math::Matrix4x4& next_world) const
{
	const InstanceAxes next(next_world);
	if (next == InstanceAxes(world)) return true;
	// Both sides of the cutoff must stay on the same side. Repeated indices always have zero area.
	return min_kept_area_sq * next.minAreaScaleSquared() > kMinAreaSquared &&
		max_rejected_area_sq * next.maxAreaScaleSquared() <= kMinAreaSquared;
}


bool RayTracingGeometry::isValidInstanceTransform(const math::Matrix4x4& world)
{
	if (world.m30 != 0 || world.m31 != 0 || world.m32 != 0 || world.m33 != 1 ||
		!std::isfinite(world.m03) || !std::isfinite(world.m13) || !std::isfinite(world.m23)) return false;
	const float determinant = InstanceAxes(world).determinant();
	return std::isfinite(determinant) && std::abs(determinant) > 1e-12f;
}

std::optional<RayTracingGeometry> RayTracingGeometry::build(std::span<const StaticMeshDraw> draws, const Options& options,
	const std::unordered_set<uint64_t>& previous_moving_meshes)
{
	if (options.native_instances && options.instanced != options.build_bvh) return std::nullopt;
	RayTracingGeometry result;
	std::unordered_map<const RenderMesh*, size_t> instance_counts;
	size_t triangle_count = 0;
	for (const StaticMeshDraw& draw : draws)
	{
		if (draw.mesh.hasRayTracingGeometry())
		{
			if (options.instanced && !options.native_instances)
			{
				++instance_counts[&draw.mesh];
			}
			if (options.build_bvh && !options.native_instances && !draw.movable && draw.mesh.vertex_buffer)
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
	// Each build uses one immutable mesh snapshot and LOD. Scale can still change which triangles survive filtering.
	std::unordered_multimap<const RenderMesh*, size_t> mesh_blas;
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
		const bool mesh_instance = options.instanced && (options.native_instances || draw.movable ||
			instance_counts.at(&draw.mesh) > 1 || result.moving_meshes.contains(vertex_id));
		const uint32_t first_triangle = static_cast<uint32_t>(result.vertices.size() / 3);
		std::vector<uint32_t> local_indices;
		if ((mesh_instance || options.native_instances) && !isValidInstanceTransform(draw.world))
		{
			return std::nullopt;
		}
		if (mesh_instance)
		{
			local_indices.reserve(mesh_indices.size());
		}
		if (surfaces && !surfaces->beginDraw(draw))
		{
			return std::nullopt;
		}
		math::AABB draw_bounds;
		const InstanceAxes axes(draw.world);
		const auto area_x = axes.y.cross(axes.z);
		const auto area_y = axes.z.cross(axes.x);
		const auto area_z = axes.x.cross(axes.y);
		double min_kept_area_sq = std::numeric_limits<double>::infinity();
		double max_rejected_area_sq = 0;
		for (size_t i = 0; i + 2 < mesh_indices.size(); i += 3)
		{
			std::array<math::Vector3, 3> local_vertices, world_vertices;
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
				local_vertices[corner] = { position[0], position[1], position[2] };
				world_vertices[corner] = point;
				indices[corner] = index;
			}
			if (options.native_instances)
			{
				// Subtracting translated FP32 positions can collapse a thin local BLAS triangle.
				// Transform its area vector instead so a late upload keeps the original primitive IDs.
				const auto area = (local_vertices[1] - local_vertices[0]).cross(local_vertices[2] - local_vertices[0]);
				const double local_sq = double(area.x) * area.x + double(area.y) * area.y + double(area.z) * area.z;
				const float world_sq = (area_x * area.x + area_y * area.y + area_z * area.z).lengthSq();
				if (!std::isfinite(local_sq) || !std::isfinite(world_sq)) return std::nullopt;
				if (world_sq <= kMinAreaSquared)
				{
					max_rejected_area_sq = std::max(max_rejected_area_sq, local_sq);
					continue;
				}
				min_kept_area_sq = std::min(min_kept_area_sq, local_sq);
			}
			else
			{
				const float area_sq = (world_vertices[1] - world_vertices[0]).cross(world_vertices[2] - world_vertices[0]).lengthSq();
				if (!std::isfinite(area_sq) || area_sq <= kMinAreaSquared) continue;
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
			if (options.native_instances)
			{
				auto& cached = result.wide_draws.back();
				cached.min_kept_area_sq = min_kept_area_sq;
				cached.max_rejected_area_sq = max_rejected_area_sq;
			}
		}
		if (mesh_instance && !local_indices.empty())
		{
			const auto [first, last] = mesh_blas.equal_range(&draw.mesh);
			auto entry = std::find_if(first, last, [&](const auto& candidate)
			{
				return result.blas_builds[candidate.second].indices == local_indices;
			});
			if (entry == last)
			{
				// The software wide hierarchy caches one filtered index stream per mesh.
				if (first != last && !options.native_instances) return std::nullopt;
				entry = mesh_blas.emplace(&draw.mesh, result.blas_builds.size());
				auto& blas = result.blas_builds.emplace_back();
				blas.mesh = &draw.mesh;
				blas.indices = std::move(local_indices);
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
