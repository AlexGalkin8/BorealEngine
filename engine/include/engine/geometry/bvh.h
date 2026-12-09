#pragma once

#include <engine/math/vector.h>

#include <cstdint>
#include <memory>
#include <span>
#include <vector>


namespace math {
struct Ray;
}  // namespace math


namespace geometry {

class Bvh final
{
public:
	struct Triangle
	{
		math::Vector3 p0;
		math::Vector3 p1;
		math::Vector3 p2;
	};

	// GPU layout shared with bvh.hlsli. The root's escape index is the total node count.
	struct Node
	{
		math::Vector3 bounds_min;
		uint32_t escape_index;
		math::Vector3 bounds_max;
		uint32_t triangle_info;  // High bits store the leaf size, low bits store the first triangle index.
	};

	struct TraceTriangle
	{
		math::Vector3 p0;
		math::Vector3 edge_1;
		math::Vector3 edge_2;
	};

	struct Hit
	{
		double t;
		math::Vector2 barycentrics;  // Weights of p1 and p2. The weight of p0 is 1 - x - y.
		uint32_t triangle_index;
	};

	static constexpr uint32_t kLeafCountShift = 28;
	static constexpr uint32_t kMaxTriangleCount = 1u << kLeafCountShift;

public:
	static std::unique_ptr<Bvh> create(std::span<const Triangle> triangles);

	std::span<const Node> getNodes() const { return nodes_; }
	std::span<const TraceTriangle> getTriangles() const { return triangles_; }

	// The interval is open and t parameterizes origin + direction * t. Hit indices refer to the input order.
	bool raycastAny(const math::Ray& ray, float min_t, float max_t) const;
	bool raycastClosest(const math::Ray& ray, float min_t, float max_t, Hit& hit) const;

private:
	Bvh() = default;

	bool raycast(const math::Ray& ray, float min_t, float max_t, Hit* closest_hit) const;

private:
	std::vector<Node> nodes_;
	std::vector<TraceTriangle> triangles_;
	std::vector<uint32_t> source_triangle_indices_;
};

}  // namespace geometry
