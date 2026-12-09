#include <engine/geometry/bvh.h>
#include <engine/math/ray.h>

#include <array>
#include <cstdio>
#include <limits>


int main()
{
	using geometry::Bvh;
	const math::Ray ray = { { 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 2.0f } };
	const auto empty = Bvh::create({});
	if (!empty || !empty->getNodes().empty() || !empty->getTriangles().empty() || empty->raycastAny(ray, 0.0f, 10.0f))
	{
		std::fputs("Empty BVH returned geometry.\n", stderr);
		return 1;
	}

	constexpr std::array depths = { 8.0f, 4.0f, 2.0f, 7.0f, 3.0f, 5.0f, 1.0f, 6.0f };
	std::array<Bvh::Triangle, depths.size() + 2> triangles = {};
	for (size_t index = 0; index < depths.size(); ++index)
	{
		const float z = depths[index];
		triangles[index + 1] = { { -1.0f, -1.0f, z }, { 1.0f, -1.0f, z }, { 0.0f, 1.0f, z } };
	}
	triangles.back().p0.x = std::numeric_limits<float>::infinity();
	const auto bvh = Bvh::create(triangles);
	if (!bvh || bvh->getNodes().size() != 3 || bvh->getNodes().front().escape_index != 3 || bvh->getTriangles().size() != depths.size())
	{
		std::fputs("BVH did not split the valid triangles into two leaves.\n", stderr);
		return 2;
	}

	Bvh::Hit hit = {};
	if (!bvh->raycastClosest(ray, 0.0f, 10.0f, hit) || hit.t != 0.5 || hit.triangle_index != 7 ||
		hit.barycentrics.x != 0.25f || hit.barycentrics.y != 0.5f)
	{
		std::fputs("Closest hit lost the ray parameter, source index or barycentrics.\n", stderr);
		return 3;
	}

	const math::Ray reverse_ray = { { 0.0f, 0.0f, 9.0f }, { 0.0f, 0.0f, -2.0f } };
	if (!bvh->raycastClosest(reverse_ray, 0.0f, 10.0f, hit) || hit.t != 0.5 || hit.triangle_index != 1)
	{
		std::fputs("Closest hit was not updated after traversing the first leaf.\n", stderr);
		return 4;
	}

	const math::Ray parallel_miss = { { 2.0f, 0.0f, 0.0f }, ray.direction };
	const math::Ray triangle_miss = { { 0.9f, 0.9f, 0.0f }, ray.direction };
	const math::Ray zero_direction = { ray.origin, {} };
	if (!bvh->raycastAny(ray, 2.1f, 2.6f) || bvh->raycastAny(ray, 0.5f, 1.0f) || bvh->raycastAny(parallel_miss, 0.0f, 10.0f) ||
		bvh->raycastAny(triangle_miss, 0.0f, 10.0f) || bvh->raycastAny(zero_direction, 0.0f, 10.0f))
	{
		std::fputs("Any-hit bounds, triangle or interval test failed.\n", stderr);
		return 5;
	}

	std::puts("BVH checks passed.");
	return 0;
}
