#pragma once

#include <engine/math/matrix.h>
#include <engine/math/vector.h>

#include <cstdint>
#include <span>
#include <vector>


namespace render {

struct RayTracingStaticDraw
{
	uint64_t vertex_id;
	uint64_t index_id;
	math::Matrix4x4 world;
	uint32_t first_triangle;
	uint32_t triangle_count;

	bool operator==(const RayTracingStaticDraw&) const = default;
};

// CPU-only partition of static triangles. Cluster ranges index primitive_ids, not the source vertex array.
struct RayTracingPartition
{
	struct Cluster
	{
		uint32_t first_primitive;
		uint32_t primitive_count;
	};

	std::vector<Cluster> clusters;
	std::vector<uint32_t> primitive_ids;

	static RayTracingPartition build(std::span<const RayTracingStaticDraw> draws, std::span<const math::Vector3> vertices,
		uint32_t max_triangles);
};

}  // namespace render
