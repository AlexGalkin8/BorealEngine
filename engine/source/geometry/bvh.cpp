#include <engine/geometry/bvh.h>

#include <engine/core/utility/assert.h>
#include <engine/math/aabb.h>
#include <engine/math/ray.h>

#include <algorithm>
#include <cmath>


namespace geometry {

namespace {

constexpr uint32_t kLeafTriangleCount = 4;
constexpr uint32_t kFirstTriangleMask = Bvh::kMaxTriangleCount - 1;
constexpr double kTriangleEdgeTolerance = 1e-6;
constexpr double kMinTriangleDeterminant = 1e-9;

using Vector3d = math::detail::Vector<double, 3>;

struct BuildTriangle
{
	Bvh::TraceTriangle triangle;
	math::AABB bounds;
	math::Vector3 center;
	uint32_t source_index;
};

static_assert(sizeof(Bvh::Node) == 32 && sizeof(Bvh::TraceTriangle) == 36);


bool isFinitePosition(const math::Vector3& position)
{
	return std::isfinite(position.x) && std::isfinite(position.y) && std::isfinite(position.z);
}


void appendBvhNodes(std::vector<Bvh::Node>& nodes, std::span<BuildTriangle> triangles, uint32_t first_triangle)
{
	math::AABB bounds;
	math::AABB centers;
	for (const BuildTriangle& triangle : triangles)
	{
		bounds.expand(triangle.bounds);
		centers.expand(triangle.center);
	}

	const size_t node_index = nodes.size();
	nodes.push_back({ bounds.min, 0, bounds.max, 0 });
	const uint32_t triangle_count = static_cast<uint32_t>(triangles.size());
	if (triangle_count <= kLeafTriangleCount)
	{
		nodes[node_index].triangle_info = (triangle_count << Bvh::kLeafCountShift) | first_triangle;
	}
	else
	{
		const math::Vector3 size = centers.size();
		const uint32_t horizontal_axis = size.x < size.z ? 2u : 0u;
		const uint32_t axis = size[horizontal_axis] < size.y ? 1u : horizontal_axis;
		const uint32_t middle = triangle_count / 2;
		std::nth_element(triangles.begin(), triangles.begin() + middle, triangles.end(), [axis](const BuildTriangle& a, const BuildTriangle& b)
		{
			return a.center[axis] < b.center[axis];
		});

		appendBvhNodes(nodes, triangles.first(middle), first_triangle);
		appendBvhNodes(nodes, triangles.subspan(middle), first_triangle + middle);
	}
	// Depth-first order lets a ray skip a whole subtree without a traversal stack.
	nodes[node_index].escape_index = static_cast<uint32_t>(nodes.size());
}


bool intersectsBounds(const math::Ray& ray, const Bvh::Node& node, double min_t, double max_t)
{
	for (uint32_t axis = 0; axis < 3; ++axis)
	{
		const double origin = ray.origin[axis];
		const double direction = ray.direction[axis];
		if (direction == 0.0)
		{
			if (origin < node.bounds_min[axis] || origin > node.bounds_max[axis])
			{
				return false;
			}
			continue;
		}
		const double t0 = (node.bounds_min[axis] - origin) / direction;
		const double t1 = (node.bounds_max[axis] - origin) / direction;
		min_t = std::max(min_t, std::min(t0, t1));
		max_t = std::min(max_t, std::max(t0, t1));
		if (min_t > max_t)
		{
			return false;
		}
	}
	return true;
}


bool intersectsTriangle(const math::Ray& ray, const Bvh::TraceTriangle& triangle, double min_t, double max_t,
	double& hit_t, math::Vector2& barycentrics)
{
	const Vector3d direction(ray.direction.x, ray.direction.y, ray.direction.z);
	const Vector3d edge_1(triangle.edge_1.x, triangle.edge_1.y, triangle.edge_1.z);
	const Vector3d edge_2(triangle.edge_2.x, triangle.edge_2.y, triangle.edge_2.z);
	const Vector3d p = direction.cross(edge_2);
	const double determinant = edge_1.dot(p);
	// Use a relative threshold so an unnormalized ray does not change the near-parallel test.
	const double scale = direction.lengthSq() * edge_1.lengthSq() * edge_2.lengthSq();
	if (determinant * determinant <= kMinTriangleDeterminant * kMinTriangleDeterminant * scale)
	{
		return false;
	}

	const Vector3d offset(static_cast<double>(ray.origin.x) - triangle.p0.x, static_cast<double>(ray.origin.y) - triangle.p0.y,
		static_cast<double>(ray.origin.z) - triangle.p0.z);
	const double inverse_determinant = 1.0 / determinant;
	const double u = offset.dot(p) * inverse_determinant;
	const Vector3d q = offset.cross(edge_1);
	const double v = direction.dot(q) * inverse_determinant;
	const double t = edge_2.dot(q) * inverse_determinant;
	if (u < -kTriangleEdgeTolerance || v < -kTriangleEdgeTolerance || u + v > 1.0 + kTriangleEdgeTolerance || t <= min_t || t >= max_t)
	{
		return false;
	}
	hit_t = t;
	barycentrics = { static_cast<float>(u), static_cast<float>(v) };
	return true;
}

}  // namespace


std::unique_ptr<Bvh> Bvh::create(std::span<const Triangle> triangles)
{
	ASSERT_MSG_RETURN_NULL(triangles.size() <= kMaxTriangleCount, "BVH triangle count exceeds the packed node format");
	std::unique_ptr<Bvh> bvh(new Bvh());
	std::vector<BuildTriangle> build_triangles;
	build_triangles.reserve(triangles.size());
	for (uint32_t index = 0; index < triangles.size(); ++index)
	{
		const Triangle& source = triangles[index];
		const TraceTriangle triangle = { source.p0, source.p1 - source.p0, source.p2 - source.p0 };
		if (!isFinitePosition(source.p0) || !isFinitePosition(source.p1) || !isFinitePosition(source.p2) ||
			!isFinitePosition(triangle.edge_1) || !isFinitePosition(triangle.edge_2) ||
			triangle.edge_1.cross(triangle.edge_2).lengthSq() == 0.0f)
		{
			continue;
		}
		math::AABB bounds(source.p0, source.p0);
		bounds.expand(source.p1);
		bounds.expand(source.p2);
		build_triangles.push_back({ triangle, bounds, bounds.center(), index });
	}
	if (!build_triangles.empty())
	{
		appendBvhNodes(bvh->nodes_, build_triangles, 0);
		bvh->triangles_.reserve(build_triangles.size());
		bvh->source_triangle_indices_.reserve(build_triangles.size());
		for (const BuildTriangle& triangle : build_triangles)
		{
			bvh->triangles_.push_back(triangle.triangle);
			bvh->source_triangle_indices_.push_back(triangle.source_index);
		}
	}
	return bvh;
}


bool Bvh::raycastAny(const math::Ray& ray, float min_t, float max_t) const
{
	return raycast(ray, min_t, max_t, nullptr);
}


bool Bvh::raycastClosest(const math::Ray& ray, float min_t, float max_t, Hit& hit) const
{
	return raycast(ray, min_t, max_t, &hit);
}


bool Bvh::raycast(const math::Ray& ray, float min_t, float max_t, Hit* closest_hit) const
{
	if (!isFinitePosition(ray.origin) || !isFinitePosition(ray.direction) || ray.direction == math::Vector3{} ||
		!(min_t >= 0.0f && min_t < max_t))
	{
		return false;
	}

	bool found = false;
	double limit = max_t;
	uint32_t node_index = 0;
	while (node_index < nodes_.size())
	{
		const Node& node = nodes_[node_index];
		if (!intersectsBounds(ray, node, min_t, limit))
		{
			node_index = node.escape_index;
			continue;
		}

		const uint32_t start = node.triangle_info & kFirstTriangleMask;
		const uint32_t end = start + (node.triangle_info >> kLeafCountShift);
		for (uint32_t index = start; index < end; ++index)
		{
			double t;
			math::Vector2 barycentrics;
			if (intersectsTriangle(ray, triangles_[index], min_t, limit, t, barycentrics))
			{
				if (!closest_hit)
				{
					return true;
				}
				*closest_hit = { t, barycentrics, source_triangle_indices_[index] };
				limit = t;
				found = true;
			}
		}
		++node_index;
	}
	return found;
}

}  // namespace geometry
