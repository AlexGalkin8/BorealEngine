#include "../../source/render/source/passes/geometry/meshdecalgrid.hpp"

#include <engine/core/asset/modelloader.h>
#include <engine/scene/resourcemanager.h>
#include <engine/scene/scene.h>
#include <engine/scene/sceneloader.h>
#include <engine/scene/sceneproducts.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <vector>


namespace {

using namespace render;

void require(bool success, const char* message)
{
	if (!success)
	{
		std::cerr << message << '\n';
		std::exit(1);
	}
}


std::vector<uint32_t> query(const MeshDecalGrid& grid, math::Vector3 p, math::Vector3 normal, bool brute_force)
{
	std::vector<uint32_t> candidates;
	if (brute_force)
	{
		for (uint32_t i = 0; i < grid.triangles.size(); ++i) candidates.push_back(i);
	}
	else
	{
		const auto cell = [](float v) { return static_cast<uint32_t>(static_cast<int32_t>(std::floor(v * kDecalCellsPerMeter))); };
		const auto x = cell(p.x), y = cell(p.y), z = cell(p.z);
		const auto mask = static_cast<uint32_t>(grid.cells.size() - 1);
		uint32_t slot = meshDecalHash(x, y, z) & mask;
		require(grid.large_count <= grid.references.size(), "oversized prefix bounds");
		candidates.assign(grid.references.begin(), grid.references.begin() + grid.large_count);
		while (grid.cells[slot].count)
		{
			const auto& bucket = grid.cells[slot];
			if (bucket.x == x && bucket.y == y && bucket.z == z)
			{
				size_t first = bucket.first;
				size_t count = bucket.count;
				if (count == kDecalSubgrid)
				{
					const auto sub = [](float v)
					{
						const auto fine = static_cast<int32_t>(std::floor(v * (kDecalCellsPerMeter * kDecalSubdivisions)));
						return static_cast<uint32_t>(fine) & (kDecalSubdivisions - 1);
					};
					const size_t index = first + sub(p.x) + kDecalSubdivisions * (sub(p.y) + kDecalSubdivisions * sub(p.z));
					require(index + 1 < grid.references.size(), "subcell directory bounds");
					first = grid.references[index];
					require(first <= grid.references[index + 1], "unordered subcell offsets");
					count = grid.references[index + 1] - first;
				}
				require(first >= grid.large_count && first <= grid.references.size(), "local range start");
				require(count <= grid.references.size() - first, "local range length");
				const auto begin = grid.references.begin() + first;
				candidates.insert(candidates.end(), begin, begin + count);
				break;
			}
			slot = (slot + 1) & mask;
		}
		const auto mid = candidates.begin() + grid.large_count;
		require(std::is_sorted(candidates.begin(), mid) && std::is_sorted(mid, candidates.end()), "unordered decal list");
		std::inplace_merge(candidates.begin(), mid, candidates.end());
		require(std::adjacent_find(candidates.begin(), candidates.end()) == candidates.end(), "duplicate decal reference");
		require(candidates.empty() || candidates.back() < grid.triangles.size(), "invalid decal triangle");
	}
	std::vector<uint32_t> result;
	float nearest = 0;
	for (auto id : candidates)
	{
		const auto& tri = grid.triangles[id];
		const auto delta = p - tri.origin;
		const float depth = -delta.dot(tri.normal);
		if (depth < -kDecalFrontTolerance || depth > kDecalDepth || normal.dot(tri.normal) < kDecalFacing) continue;
		const float b = delta.dot(tri.gradient_b), c = delta.dot(tri.gradient_c);
		if (b < -kDecalBarycentricTolerance || c < -kDecalBarycentricTolerance || b + c > 1.f + kDecalBarycentricTolerance) continue;
		if (result.empty() || tri.layer != grid.triangles[result.back()].layer) result.push_back(id);
		else if (std::abs(depth) < nearest) result.back() = id;
		else continue;
		nearest = std::abs(depth);
	}
	return result;
}


void checkTiltedDecal()
{
	// A sloped triangle spans at least 6 x 6 x 3 cells, most of them outside its projection.
	const math::Vector3 a{ -.75f, -.75f, -.25f }, ab{ 1.5f, 0.f, .75f }, ac{ 0.f, 1.5f, 0.f };
	asset::LoadedMeshData mesh;
	for (const auto& p : { a, a + ab, a + ac })
	{
		auto& vertex = mesh.vertices.emplace_back();
		for (uint32_t i = 0; i < 3; ++i) vertex.position[i] = p[i];
	}
	mesh.indices = { 0, 1, 2 };
	const MaterialConstants paint{};
	const MeshDecalSource source{ mesh, paint, math::Matrix4x4::identity(), 0, false };
	MeshDecalGrid grid;
	require(buildMeshDecalGrid({ &source, 1 }, grid) && grid.triangles.size() == 1, "tilted decal grid");
	require(grid.large_count == 0 && grid.references.size() < 6 * 6 * 3, "prune cells outside the triangular prism");
	const auto normal = grid.triangles[0].normal;
	for (int i = 0; i <= 48; ++i)
	{
		for (int j = 0; j <= 48 - i; ++j)
		{
			const auto surface = a + ab * (i / 48.f) + ac * (j / 48.f);
			for (float depth : { -kDecalFrontTolerance, 0.f, .01f, kDecalDepth })
			{
				const auto p = surface - normal * depth;
				const auto hits = query(grid, p, normal, false);
				require(hits == query(grid, p, normal, true), "tilted projection edge or depth boundary");
				if (depth == 0.f) require(hits.size() == 1, "missing tilted surface");
			}
		}
	}
}


void checkLongEdge()
{
	// A 0.7 mm overhang on a 100 m edge is inside the barycentric tolerance but crosses X = 0.
	asset::LoadedMeshData mesh;
	const math::Vector3 a{ .0006f, .02f, .1f }, b{ 100.0006f, .02f, .1f }, c{ .0006f, .12f, .1f };
	for (const auto& p : { a, b, c })
	{
		auto& vertex = mesh.vertices.emplace_back();
		for (uint32_t i = 0; i < 3; ++i) vertex.position[i] = p[i];
	}
	mesh.indices = { 0, 1, 2 };
	const MaterialConstants paint{};
	const MeshDecalSource source{ mesh, paint, math::Matrix4x4::identity(), 0, false };
	MeshDecalGrid grid;
	require(buildMeshDecalGrid({ &source, 1 }, grid) && grid.large_count == 0, "long decal grid");
	const math::Vector3 p{ -.0001f, .05f, .1f }, normal{ 0.f, 0.f, 1.f };
	const auto hits = query(grid, p, normal, false);
	require(hits.size() == 1 && hits == query(grid, p, normal, true), "long edge near cell border");
}


void checkFixture()
{
	asset::LoadedMeshData mesh;
	for (float y : { 0.f, 1.f })
	{
		for (float x : { 0.f, 1.f })
		{
			auto& vertex = mesh.vertices.emplace_back();
			vertex.position[0] = vertex.texcoord[0] = x;
			vertex.position[1] = vertex.texcoord[1] = y;
			std::ranges::fill(vertex.color, 1.f);
		}
	}
	mesh.indices = { 0, 1, 2, 1, 3, 2, 0, 0, 1 };
	auto world = math::Matrix4x4::identity();
	world.m00 = -2.f;
	world.m11 = 3.f;
	MaterialConstants paint{ { .2f, .2f, .2f, .35f } };
	const MeshDecalSource wall{ mesh, paint, world, 0, true };
	MeshDecalGrid grid;
	require(buildMeshDecalGrid({ &wall, 1 }, grid) && grid.triangles.size() == 2, "degenerate triangle rejection");
	const math::Vector3 normal{ 0, 0, 1 };
	const math::Vector3 point{ -1, 1.5f, -.01f };
	const auto ids = query(grid, point, normal, false);
	require(ids.size() == 1 && ids.front() == 0, "mirrored wall, negative cell, one contribution at shared edge");
	const auto& tri = grid.triangles[0];
	const auto delta = point - tri.origin;
	const auto uv = tri.uv + tri.uv_b * delta.dot(tri.gradient_b) + tri.uv_c * delta.dot(tri.gradient_c);
	require(std::abs(uv.x - .5f) < 1e-5f && std::abs(uv.y - .5f) < 1e-5f, "decal UV under nonuniform scale");
	require(std::abs(std::lerp(.8f, tri.color_a.x, tri.color_a.w) - .59f) < 1e-6f, "linear alpha blend");
	require(query(grid, point, -normal, false).empty(), "backface rejection");
	require(query(grid, { -1, 1.5f, -.1f }, normal, false).empty(), "projection depth");
	require(query(grid, { -1, 1.5f, .01f }, normal, false).empty(), "front tolerance");

	// A one-centimeter cone and matching raster differentials must see the same footprint on this axis-aligned chart.
	const auto gradient_u = tri.gradient_b * tri.uv_b.x + tri.gradient_c * tri.uv_c.x;
	const auto gradient_v = tri.gradient_b * tri.uv_b.y + tri.gradient_c * tri.uv_c.y;
	const float cone = .01f;
	const float mip = std::log2(cone) + .5f * std::log2(std::max(gradient_u.lengthSq(), gradient_v.lengthSq()) * 1024.f * 1024.f);
	require(std::abs(mip - std::log2(cone * 1024.f / 2.f)) < 1e-5f, "decal mip from world footprint");

	// Keep one grid even across the old texture table boundary. Check the shared edge at every layer.
	std::vector<MeshDecalSource> stack;
	for (uint32_t texture = 0; texture < 19; ++texture) stack.push_back({ mesh, paint, world, texture, true });
	require(buildMeshDecalGrid(stack, grid), "unbounded decal texture table");
	const auto stacked = query(grid, point, normal, false);
	require(stacked.size() == stack.size() && stacked == query(grid, point, normal, true), "one projection per layer");
	float premultiplied = 0.f, opacity = 0.f, raster = .8f;
	for (size_t i = 0; i < stacked.size(); ++i)
	{
		const auto& hit = grid.triangles[stacked[i]];
		require(hit.layer == i && hit.texture_index == i, "stable texture and layer order");
		const float color = hit.color_a.x * (i % 2 ? .5f : 1.f);
		const float alpha = hit.color_a.w;
		premultiplied = std::lerp(premultiplied, color, alpha);
		opacity = std::lerp(opacity, 1.f, alpha);
		raster = std::lerp(raster, color, alpha);
	}
	require(std::abs(premultiplied + (1.f - opacity) * .8f - raster) < 1e-6f, "ray and raster color composition");

	world.m00 = -2000.f;
	const std::array layers{ wall, MeshDecalSource{ mesh, paint, world, 1, true }, wall };
	require(buildMeshDecalGrid(layers, grid) && grid.large_count == 2, "large prism fallback");
	const auto overlap = query(grid, point, normal, false);
	require(overlap.size() == 3 && overlap == query(grid, point, normal, true), "ordered overlapping layers");
	// Dense local layers on both sides of the oversized prefix, including a deeper layer
	// that is visible even in a subcell with no local triangles.
	std::vector<MeshDecalSource> dense(12, wall);
	dense.push_back(layers[1]);
	world.m23 = -.1875f;
	dense.push_back({ mesh, paint, world, 1, true });
	for (int i = 0; i < 12; ++i) dense.push_back(wall);
	require(buildMeshDecalGrid(dense, grid) && grid.large_count == 4, "dense grid with oversized decals");
	require(std::ranges::any_of(grid.cells, [](const auto& cell) { return cell.count == kDecalSubgrid; }), "missing subgrid");
	const auto check = [&](math::Vector3 p, size_t count)
	{
		const auto hits = query(grid, p, normal, false);
		require(hits.size() == count && hits == query(grid, p, normal, true), "subcell projection or order");
	};
	check({ -.21875f, .03125f, -.21875f }, 1);
	check({ -.03125f, .21875f, -.03125f }, 25);
	check(point, 25);
	for (int i = -8; i <= 0; ++i)
	{
		const float x = i / (kDecalCellsPerMeter * kDecalSubdivisions);
		check({ std::nextafter(x, -1.f), .125f, -kDecalDepth }, 25);
		check({ x, .125f, -.025f }, 25);
		check({ std::nextafter(x, 1.f), .125f, kDecalFrontTolerance }, 25);
	}

	mesh.indices[0] = 42;
	require(!buildMeshDecalGrid(layers, grid), "invalid vertex index");
}


void checkSponza(const std::filesystem::path& root)
{
	auto level = scene::SceneLoader::loadFromFile("intel_sponza", asset::assetPathText(root));
	require(level != nullptr, "load Intel Sponza");
	auto& resources = level->getResourceManager();
	std::vector<MeshDecalSource> sources;
	std::array<MaterialConstants, 3> materials;
	for (const auto& actor : level->getStaticMeshActors())
	{
		for (const auto& slot : actor->getMeshRenderer().getMeshSlots())
		{
			if (slot.role != scene::EMeshRole::kMeshDecal) continue;
			require(sources.size() < materials.size(), "unexpected extra decal");
			const auto& model = resources.getOrLoadModel({}, slot.mesh.resource_path);
			const auto it = std::ranges::find_if(model.primitives, [&](const auto& primitive)
			{
				return primitive.mesh_index == slot.mesh.mesh_index && primitive.primitive_index == slot.mesh.primitive_index;
			});
			require(it != model.primitives.end(), "missing decal mesh");
			const auto& material = model.materials.at(it->material_index);
			auto& constants = materials[sources.size()];
			std::copy_n(material.base_color_factor, 4, constants.base_color_factor);
			require(material.base_color_texture_index >= 0 && std::abs(constants.base_color_factor[3] - .35f) < 1e-5f, "decal mask and tint");
			const auto world = actor->getTransform().toMatrix4x4() * slot.local_transform;
			sources.push_back({ it->mesh_data, constants, world, 0, false });
		}
	}
	MeshDecalGrid grid;
	require(sources.size() == 3 && buildMeshDecalGrid(sources, grid), "three decal layers");
	require(grid.triangles.size() == 8138, "Sponza LOD0 triangle count");
	const auto occupied = std::ranges::count_if(grid.cells, [](const auto& c) { return c.count > 0; });
	const auto split = std::ranges::count_if(grid.cells, [](const auto& c) { return c.count == kDecalSubgrid; });
	constexpr size_t kOffsets = kDecalSubdivisions * kDecalSubdivisions * kDecalSubdivisions + 1;
	std::cout << "Sponza: " << grid.triangles.size() << " triangles, " << occupied << " cells, " << split << " subdivided, "
		<< grid.references.size() - split * kOffsets << " references, " << grid.references.size() * sizeof(uint32_t) << " bytes\n";
	size_t checked = 0;
	for (size_t i = 0; i < grid.triangles.size(); i += 13)
	{
		const auto& tri = grid.triangles[i];
		const float b = .31f, c = .27f;
		const auto n = tri.gradient_b.cross(tri.gradient_c);
		const auto point = tri.origin + (tri.gradient_c.cross(n) * b + n.cross(tri.gradient_b) * c) / n.lengthSq() - tri.normal * .012f;
		const auto hits = query(grid, point, tri.normal, false);
		require(!hits.empty() && hits == query(grid, point, tri.normal, true), "grid vs exhaustive projection");
		++checked;
	}
	std::cout << checked << " grid queries matched brute force\n";
	asset::AssetRegistry registry;
	require(registry.scan(root, asset::EScanMode::kReadOnly), "scan models");
	for (const char* floor : { "1st_floor", "2nd_floor", "3rd_floor" })
	{
		const auto path = root / "models/intel_sponza" / floor / (std::string("decals_") + floor + ".bmodel");
		const auto id = asset::inspectModelAsset(path);
		require(id.has_value(), "inspect decal model");
		const auto branch = scene::loadModelBranch(registry, id->guid, resources);
		require(branch && branch->getStaticMeshActors().size() == 1, "load standalone model");
		const auto& slots = branch->getStaticMeshActors().front()->getMeshRenderer().getMeshSlots();
		require(slots.size() == 1 && slots.front().role == scene::EMeshRole::kMeshDecal, "standalone decal role");
	}
}

}  // namespace


int main(int argc, char** argv)
{
	checkTiltedDecal();
	checkLongEdge();
	checkFixture();
	if (argc > 1) checkSponza(std::filesystem::absolute(argv[1]));
	std::cout << "Mesh decal checks passed\n";
}
