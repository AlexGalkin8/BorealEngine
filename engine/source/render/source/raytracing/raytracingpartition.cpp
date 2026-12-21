#include "raytracingpartition.hpp"

#include <engine/math/aabb.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>


namespace render {

namespace {

struct SpatialTriangle
{
	math::Vector3 center;
	uint32_t index;
};

void partitionSpatialTriangles(std::span<SpatialTriangle> triangles, std::span<const math::Vector3> vertices,
	uint32_t first, uint32_t max_triangles, std::vector<RayTracingPartition::Cluster>& clusters)
{
	if (triangles.size() <= max_triangles)
	{
		clusters.push_back({ first, static_cast<uint32_t>(triangles.size()) });
		return;
	}
	math::AABB bounds;
	for (const SpatialTriangle& triangle : triangles)
	{
		bounds.expand(triangle.center);
	}
	const math::Vector3 extent = bounds.size();
	constexpr uint32_t kBinCount = 16;
	struct Bin
	{
		math::AABB bounds;
		uint32_t count = 0;
	};
	// Evaluate a binned surface area heuristic over the three centroid axes.
	std::array<std::array<Bin, kBinCount>, 3> bins{};
	const auto bin_index = [&](const SpatialTriangle& triangle, uint32_t axis)
	{
		const float position = (triangle.center[axis] - bounds.min[axis]) / extent[axis];
		return std::min(kBinCount - 1, static_cast<uint32_t>(std::clamp(position, 0.0f, 1.0f) * kBinCount));
	};
	for (const SpatialTriangle& triangle : triangles)
	{
		math::AABB triangle_bounds;
		for (uint32_t corner = 0; corner < 3; ++corner)
		{
			triangle_bounds.expand(vertices[size_t{ triangle.index } * 3 + corner]);
		}
		for (uint32_t axis = 0; axis < 3; ++axis)
		{
			if (extent[axis] > 0.0f && std::isfinite(extent[axis]))
			{
				Bin& bin = bins[axis][bin_index(triangle, axis)];
				++bin.count;
				bin.bounds.expand(triangle_bounds);
			}
		}
	}
	const auto cost = [](const Bin& bin)
	{
		const math::Vector3 size = bin.bounds.size();
		return static_cast<double>(bin.count) * (static_cast<double>(size.x) * size.y +
			static_cast<double>(size.x) * size.z + static_cast<double>(size.y) * size.z);
	};
	double best_cost = std::numeric_limits<double>::max();
	uint32_t best_axis = 0;
	uint32_t best_split = kBinCount;
	// Bound split imbalance to keep the cluster build depth and cluster count practical.
	const size_t min_child = triangles.size() / 8;
	for (uint32_t axis = 0; axis < 3; ++axis)
	{
		std::array<Bin, kBinCount> suffix{};
		for (uint32_t i = kBinCount; i-- > 0;)
		{
			if (i + 1 < kBinCount)
			{
				suffix[i] = suffix[i + 1];
			}
			if (bins[axis][i].count)
			{
				suffix[i].count += bins[axis][i].count;
				suffix[i].bounds.expand(bins[axis][i].bounds);
			}
		}
		Bin prefix;
		for (uint32_t i = 0; i + 1 < kBinCount; ++i)
		{
			if (bins[axis][i].count)
			{
				prefix.count += bins[axis][i].count;
				prefix.bounds.expand(bins[axis][i].bounds);
			}
			const Bin& right = suffix[i + 1];
			if (prefix.count < min_child || right.count < min_child || !prefix.count || !right.count)
			{
				continue;
			}
			const double candidate = cost(prefix) + cost(right);
			if (candidate < best_cost)
			{
				best_cost = candidate;
				best_axis = axis;
				best_split = i;
			}
		}
	}
	size_t middle = triangles.size() / 2;
	if (best_split < kBinCount)
	{
		middle = std::partition(triangles.begin(), triangles.end(), [&](const SpatialTriangle& triangle)
		{
			return bin_index(triangle, best_axis) <= best_split;
		}) - triangles.begin();
	}
	else
	{
		uint32_t axis = extent.y > extent.x ? 1 : 0;
		axis = extent.z > extent[axis] ? 2 : axis;
		std::nth_element(triangles.begin(), triangles.begin() + middle, triangles.end(), [axis](const SpatialTriangle& a, const SpatialTriangle& b)
		{
			return a.center[axis] < b.center[axis] || (a.center[axis] == b.center[axis] && a.index < b.index);
		});
	}
	partitionSpatialTriangles(triangles.first(middle), vertices, first, max_triangles, clusters);
	partitionSpatialTriangles(triangles.subspan(middle), vertices, first + static_cast<uint32_t>(middle), max_triangles, clusters);
}

}  // namespace


RayTracingPartition RayTracingPartition::build(std::span<const RayTracingStaticDraw> draws, std::span<const math::Vector3> vertices,
	uint32_t max_triangles)
{
	if (!max_triangles || vertices.size() % 3 != 0 || vertices.size() / 3 > UINT32_MAX)
	{
		return {};
	}
	// Local instances can leave gaps between the ranges of world-space triangles.
	size_t count = 0;
	size_t previous_end = 0;
	for (const auto& draw : draws)
	{
		const size_t end = size_t{ draw.first_triangle } + draw.triangle_count;
		if (draw.first_triangle < previous_end || end > vertices.size() / 3)
		{
			return {};
		}
		count += draw.triangle_count;
		previous_end = end;
	}
	if (!count)
	{
		return {};
	}

	std::vector<SpatialTriangle> triangles;
	triangles.reserve(count);
	for (const auto& draw : draws)
	{
		for (uint32_t index = draw.first_triangle; index < draw.first_triangle + draw.triangle_count; ++index)
		{
			const size_t vertex = size_t{ index } * 3;
			const math::Vector3 center = vertices[vertex] / 3.0f + vertices[vertex + 1] / 3.0f + vertices[vertex + 2] / 3.0f;
			triangles.push_back({ center, index });
		}
	}

	RayTracingPartition result;
	partitionSpatialTriangles(triangles, vertices, 0, max_triangles, result.clusters);
	result.primitive_ids.reserve(count);
	for (const auto& triangle : triangles)
	{
		result.primitive_ids.push_back(triangle.index);
	}
	return result;
}

}  // namespace render
