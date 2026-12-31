#include "meshdecalgrid.hpp"

#include <engine/core/asset/modelloader.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <map>


namespace render {

namespace {

using Cell = std::array<int32_t, 3>;
using Bins = std::map<Cell, std::vector<uint32_t>>;

static_assert(sizeof(MeshDecalCell) == 20);
static_assert(sizeof(MeshDecalTriangle) == 132);
static_assert(sizeof(MeshDecalConstants) == 76);
static_assert(sizeof(MeshDecalGridConstants) == 8);


math::Vector3 position(const math::Matrix4x4& world, const asset::LoadedMeshData::Vertex& vertex)
{
	const float* p = vertex.position;
	const auto transformed = world * math::Vector4{ p[0], p[1], p[2], 1.0f };
	return { transformed.x, transformed.y, transformed.z };
}


math::Vector4 color(const MaterialConstants& material, const asset::LoadedMeshData::Vertex& vertex)
{
	const auto& f = material.base_color_factor;
	const auto& c = vertex.color;
	return { f[0] * c[0], f[1] * c[1], f[2] * c[2], f[3] * c[3] };
}


// Test the whole cell against the GPU's projection planes. A triangle's world AABB
// can otherwise fill many cells that never contribute to a hit or a raster pixel.
bool mayCoverCell(const MeshDecalTriangle& tri, int32_t x, int32_t y, int32_t z, float edge = 1.f / kDecalCellsPerMeter)
{
	const math::Vector3 center{ (x + .5f) * edge, (y + .5f) * edge, (z + .5f) * edge };
	const auto delta = center - tri.origin;

	// Expand the box for rounding in the cell center, GPU subtraction and dot products.
	math::Vector3 extent;
	for (uint32_t i = 0; i < 3; ++i)
	{
		const float scale = std::abs(center[i]) + std::abs(tri.origin[i]) + edge;
		extent[i] = .5f * edge + 16.f * std::numeric_limits<float>::epsilon() * scale;
	}
	const auto radius = [&](const math::Vector3& axis)
	{
		return extent.x * std::abs(axis.x) + extent.y * std::abs(axis.y) + extent.z * std::abs(axis.z);
	};
	const float depth = -delta.dot(tri.normal);
	const float depth_radius = radius(tri.normal);
	if (depth + depth_radius < -kDecalFrontTolerance || depth - depth_radius > kDecalDepth) return false;

	const float b = delta.dot(tri.gradient_b), c = delta.dot(tri.gradient_c);
	const float rb = radius(tri.gradient_b), rc = radius(tri.gradient_c);
	if (b + rb < -kDecalBarycentricTolerance || c + rc < -kDecalBarycentricTolerance) return false;

	// The third edge uses a single plane. Bound FP32 cancellation in the two dot products separately.
	const auto sum = tri.gradient_b + tri.gradient_c;
	const auto absoluteDot = [&](const math::Vector3& axis)
	{
		return std::abs(delta.x * axis.x) + std::abs(delta.y * axis.y) + std::abs(delta.z * axis.z);
	};
	const float error = 16.f * std::numeric_limits<float>::epsilon() *
		(absoluteDot(tri.gradient_b) + absoluteDot(tri.gradient_c) + rb + rc);
	return b + c - radius(sum) <= 1.f + kDecalBarycentricTolerance + error;
}


// Subdivide only long lists. Most hits use the original range without an extra buffer lookup.
void appendCell(const Cell& key, const std::vector<uint32_t>& ids, MeshDecalGrid& grid, MeshDecalCell& cell)
{
	constexpr int32_t kSide = kDecalSubdivisions;
	static_assert(std::has_single_bit(kDecalSubdivisions));
	constexpr uint32_t kChildren = kSide * kSide * kSide;
	constexpr size_t kMinTriangles = 9;
	constexpr float kEdge = 1.f / (kDecalCellsPerMeter * kSide);

	// Keep the flat list if fine coordinates or the largest possible table would overflow.
	const auto can_scale = [](int32_t v) { return v >= INT32_MIN / kSide && v <= INT32_MAX / kSide; };
	const size_t max_words = kChildren + 1 + ids.size() * kChildren;
	if (ids.size() < kMinTriangles || max_words > UINT32_MAX - grid.references.size() || !std::ranges::all_of(key, can_scale))
	{
		grid.references.insert(grid.references.end(), ids.begin(), ids.end());
		return;
	}

	cell.count = kDecalSubgrid;
	uint32_t offset = cell.first;
	grid.references.resize(grid.references.size() + kChildren + 1);
	grid.references[offset] = static_cast<uint32_t>(grid.references.size());
	for (int32_t z = 0; z < kSide; ++z)
		for (int32_t y = 0; y < kSide; ++y)
			for (int32_t x = 0; x < kSide; ++x)
			{
				const Cell sub{ key[0] * kSide + x, key[1] * kSide + y, key[2] * kSide + z };
				for (const auto id : ids)
				{
					if (mayCoverCell(grid.triangles[id], sub[0], sub[1], sub[2], kEdge)) grid.references.push_back(id);
				}
				grid.references[++offset] = static_cast<uint32_t>(grid.references.size());
			}
}


bool insertTriangle(const MeshDecalSource& source, uint32_t layer, size_t first, Bins& bins, MeshDecalGrid& grid)
{
	const auto& mesh = source.mesh;
	const auto ia = mesh.indices[first];
	const auto ib = mesh.indices[first + (source.mirrored ? 2 : 1)];
	const auto ic = mesh.indices[first + (source.mirrored ? 1 : 2)];
	if (std::max({ ia, ib, ic }) >= mesh.vertices.size()) return false;
	const auto& a = mesh.vertices[ia];
	const auto& b = mesh.vertices[ib];
	const auto& c = mesh.vertices[ic];
	const auto p = position(source.world, a);
	const auto q = position(source.world, b);
	const auto r = position(source.world, c);
	const auto ab = q - p;
	const auto ac = r - p;
	const auto cross = ab.cross(ac);
	const float area_sq = cross.lengthSq();
	if (!std::isfinite(area_sq)) return false;
	if (area_sq <= 1e-20f) return true;

	const auto normal = cross / std::sqrt(area_sq);
	// Dual basis projects a world displacement directly to barycentric coordinates B and C.
	const uint32_t id = static_cast<uint32_t>(grid.triangles.size());
	grid.triangles.push_back({
		p, layer, normal, source.texture_index, ac.cross(cross) / area_sq, source.material.flags, cross.cross(ab) / area_sq,
		{ a.texcoord[0], a.texcoord[1] }, { b.texcoord[0] - a.texcoord[0], b.texcoord[1] - a.texcoord[1] },
		{ c.texcoord[0] - a.texcoord[0], c.texcoord[1] - a.texcoord[1] },
		color(source.material, a), color(source.material, b), color(source.material, c)
	});

	Cell lo{}, hi{};
	size_t volume = 1;
	for (uint32_t axis = 0; axis < 3; ++axis)
	{
		const float back = -normal[axis] * kDecalDepth;
		const auto [min_coord, max_coord] = std::minmax({ p[axis], q[axis], r[axis] });
		// Two barycentric weights can be negative by the projection tolerance at a vertex.
		const float margin = std::abs(normal[axis]) * kDecalFrontTolerance + 2.f * kDecalBarycentricTolerance * (max_coord - min_coord);
		const float padding = std::max(kDecalFrontTolerance, margin);
		const float low = min_coord + std::min(back, 0.0f) - padding;
		const float high = max_coord + std::max(back, 0.0f) + padding;
		const float start = std::floor(low * kDecalCellsPerMeter);
		const float end = std::floor(high * kDecalCellsPerMeter);
		if (start < -1e9f || end > 1e9f) return false;
		lo[axis] = static_cast<int32_t>(start);
		hi[axis] = static_cast<int32_t>(end);
		volume *= static_cast<size_t>(hi[axis] - lo[axis] + 1);
		if (volume > 4096)
		{
			// Keep oversized prisms in a sorted prefix instead of replicating millions of references.
			grid.references.push_back(id);
			return true;
		}
	}
	for (int32_t z = lo[2]; z <= hi[2]; ++z)
		for (int32_t y = lo[1]; y <= hi[1]; ++y)
			for (int32_t x = lo[0]; x <= hi[0]; ++x)
				if (mayCoverCell(grid.triangles[id], x, y, z)) bins[{ x, y, z }].push_back(id);
	return true;
}

}  // namespace


bool buildMeshDecalGrid(std::span<const MeshDecalSource> sources, MeshDecalGrid& grid)
{
	grid = {};
	if (sources.size() > UINT32_MAX) return false;
	Bins bins;
	for (size_t layer = 0; layer < sources.size(); ++layer)
	{
		const auto& source = sources[layer];
		const size_t count = source.mesh.indices.size();
		if (source.texture_index == UINT32_MAX || count % 3 || count / 3 > UINT32_MAX - grid.triangles.size()) return false;
		for (size_t i = 0; i < count; i += 3)
		{
			if (!insertTriangle(source, static_cast<uint32_t>(layer), i, bins, grid)) return false;
		}
	}

	grid.large_count = static_cast<uint32_t>(grid.references.size());
	if (bins.size() > (1u << 29)) return false;
	grid.cells.resize(std::bit_ceil(bins.size() * 2));
	const uint32_t mask = static_cast<uint32_t>(grid.cells.size() - 1);
	for (const auto& [key, ids] : bins)
	{
		if (ids.size() == kDecalSubgrid || ids.size() > UINT32_MAX - grid.references.size()) return false;
		const auto x = static_cast<uint32_t>(key[0]);
		const auto y = static_cast<uint32_t>(key[1]);
		const auto z = static_cast<uint32_t>(key[2]);
		uint32_t slot = meshDecalHash(x, y, z) & mask;
		while (grid.cells[slot].count) slot = (slot + 1) & mask;
		grid.cells[slot] = { x, y, z, static_cast<uint32_t>(grid.references.size()), static_cast<uint32_t>(ids.size()) };
		appendCell(key, ids, grid, grid.cells[slot]);
	}
	return true;
}

}  // namespace render
