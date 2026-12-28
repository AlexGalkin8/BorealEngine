#include "meshdecalgrid.hpp"

#include <engine/core/asset/modelloader.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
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
		const float low = std::min({ p[axis], q[axis], r[axis] }) + std::min(back, 0.0f) - kDecalFrontTolerance;
		const float high = std::max({ p[axis], q[axis], r[axis] }) + std::max(back, 0.0f) + kDecalFrontTolerance;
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
				bins[{ x, y, z }].push_back(id);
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
		if (ids.size() > UINT32_MAX - grid.references.size()) return false;
		const auto x = static_cast<uint32_t>(key[0]);
		const auto y = static_cast<uint32_t>(key[1]);
		const auto z = static_cast<uint32_t>(key[2]);
		uint32_t slot = meshDecalHash(x, y, z) & mask;
		while (grid.cells[slot].count) slot = (slot + 1) & mask;
		grid.cells[slot] = { x, y, z, static_cast<uint32_t>(grid.references.size()), static_cast<uint32_t>(ids.size()) };
		grid.references.insert(grid.references.end(), ids.begin(), ids.end());
	}
	return true;
}

}  // namespace render
