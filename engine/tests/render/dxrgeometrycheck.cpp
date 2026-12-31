#include "raytracing/raytracinggeometry.hpp"
#include "resourcecache.hpp"
#include "staticmeshdraw.hpp"

#include <engine/render/interface/texture.h>

#include <cstdio>
#include <limits>
#include <span>
#include <stdexcept>
#include <vector>


namespace {

using namespace render;
using Geometry = RayTracingGeometry;
using Lod = ERayTracingGeometryLod;

class WhiteTexture final : public ITexture
{
public:
	WhiteTexture() : ITexture(Desc{}) {}
	bool uploadPixels(const void*, uint32_t, ICommandList*) override { return false; }
	void setGpuDebugName() override {}
};


void check(bool passed, const char* message)
{
	if (!passed) throw std::runtime_error(message);
}


void checkTransformFiltering()
{
	const WhiteTexture white;
	const Geometry::Options native{ Lod::kHigh, nullptr, true, true, true, true };
	asset::LoadedMeshData source;
	source.vertices.resize(4);
	source.vertices[1].position[0] = 1;
	source.vertices[2].position[1] = 1;
	source.vertices[3].position[0] = 1e-4f;
	source.indices = { 0, 3, 2, 0, 1, 2, 0, 0, 0 };
	RenderMesh mesh{};
	mesh.source_geometry = &source;
	StaticMeshDraw draw{ mesh, math::Matrix4x4::identity(), {} };
	const std::span<const StaticMeshDraw> one{ &draw, 1 };
	const auto initial = Geometry::build(one, native, {});
	check(initial && initial->hit_remap.at(0).triangle_count == 2, "Unexpected initial primitive count");

	// The first triangle is narrower than one float ULP at the translated origin.
	draw.world.m03 = 4096;
	const auto translated = Geometry::build(one, native, {});
	check(translated && initial->wide_draws.at(0).canPreserveTopology(draw.world), "Translation forced a rebuild");
	const auto& indices = initial->blas_builds.at(0).indices;
	const bool same_indices = translated->blas_builds.at(0).indices == indices;
	auto rotation = math::Matrix4x4::identity();
	rotation.m00 = rotation.m11 = rotation.m10 = 0.70710677f;
	rotation.m01 = -rotation.m10;
	const bool refit = initial->wide_draws.at(0).canPreserveTopology(rotation);
	std::printf("Translation: %zu -> %zu triangles. Rotation with a repeated index: %s\n",
		indices.size() / 3, translated->blas_builds.at(0).indices.size() / 3, refit ? "refit" : "rebuild");
	check(same_indices, "Translation changed native primitive order");
	check(refit, "A repeated index must not force a rebuild on rotation");

	const Geometry::Options surfaces{ Lod::kHigh, &white, false, false, true, true };
	const auto late = Geometry::build(one, surfaces, {});
	check(late && late->instances.empty() && late->blas_builds.empty() && late->vertices.size() == indices.size() &&
		late->surfaces.triangles.size() == 2 && late->surfaces.triangles[0].vertices[1] == 3 &&
		late->surfaces.triangles[1].vertices[1] == 1, "Late surfaces lost the thin triangle or changed its primitive ID");

	// For every accepted refit, fresh extraction and material-only extraction must agree with the original BLAS.
	for (const float scale : { 1e-7f, 1e-6f, 1e-5f, 0.1f, 0.5f, 1.0f, 32.0f })
	{
		draw.world = rotation;
		draw.world.m00 *= scale;
		draw.world.m10 *= scale;
		draw.world.m02 = 0.25f;
		draw.world.m03 = 4096;
		const auto rebuilt = Geometry::build(one, native, {});
		const auto materials = Geometry::build(one, surfaces, {});
		check(rebuilt && materials && rebuilt->vertices == materials->vertices, "Material-only build changed the triangle stream");
		const auto& rebuilt_indices = rebuilt->blas_builds.at(0).indices;
		const bool reuse = initial->wide_draws.at(0).canPreserveTopology(draw.world);
		check(!reuse || rebuilt_indices == indices, "Refit accepted a changed primitive stream");
		check(scale < 0.1f || reuse, "Ordinary rotation and scaling forced a rebuild");
		check(scale > 1e-7f || (!reuse && rebuilt_indices.size() == 3), "Extreme scale failed to reject the thin triangle");
	}
}


void checkInstances()
{
	const WhiteTexture white;
	const Geometry::Options native{ Lod::kHigh, &white, true, true, true, true };
	asset::LoadedMeshData source;
	source.vertices.resize(4);
	source.vertices[1].position[0] = 1;
	source.vertices[2].position[1] = 1;
	source.vertices[3].position[0] = 1e-4f;
	source.indices = { 0, 1, 2, 0, 3, 2 };
	RenderMesh mesh{};
	mesh.source_geometry = &source;
	const auto identity = math::Matrix4x4::identity();
	StaticMeshDraw draw{ mesh, identity, {} };
	const std::span<const StaticMeshDraw> one{ &draw, 1 };
	const auto single = Geometry::build(one, native, {});
	check(single && single->blas_builds.size() == 1 && single->instances.size() == 1 && single->spatial_draws.empty(),
		"A static singleton needs both a local BLAS and a TLAS instance");
	const auto wide = Geometry::build(one, { Lod::kHigh, nullptr, true, true, false }, {});
	check(wide && wide->spatial_draws.size() == 1 && wide->instances.empty(), "Software lost static partitioning");

	auto mirror = identity;
	mirror.m00 = -1;
	mirror.m03 = 2;
	auto scaled = identity;
	scaled.m00 = 1e-7f;
	RenderMesh transparent = mesh;
	transparent.alpha_mode = asset::EAlphaMode::kBlend;
	StaticMeshDraw draws[] = { { mesh, identity, {} }, { transparent, identity, {} }, { mesh, scaled, {} },
		{ mesh, mirror, {} }, { mesh, scaled, {} } };
	draws[3].mirrored = true;
	draws[4].movable = true;
	auto scene = Geometry::build(draws, native, {});
	check(scene && scene->instances.size() == 4 && scene->wide_draws.size() == 4 && scene->hit_remap.size() == 4 &&
		scene->blas_builds.size() == 2 && scene->instance_blas == std::vector<size_t>{ 0, 1, 0, 1 }, "Incorrect filtered BLAS sharing");
	scene->prepareLocalPositions();
	check(scene->blas_builds[0].positions[1].x == 1 && scene->blas_builds[0].indices == std::vector<uint32_t>{ 0, 1, 2, 0, 3, 2 } &&
		scene->blas_builds[1].indices == std::vector<uint32_t>{ 0, 1, 2 }, "Local winding or triangle filtering changed");
	const auto& remap = scene->hit_remap[2];
	check(remap.mirrored == 1 && remap.first_triangle == 3 && remap.triangle_count == 2 && !remap.uses_primitive_remap,
		"Mirrored instance lost its global triangle range");
	const auto& triangle = scene->surfaces.triangles.at(3);
	check(triangle.material == 2 && triangle.vertices[1] == 2 && triangle.vertices[2] == 1 &&
		scene->vertices.at(10).x == 2 && scene->vertices.at(11).x == 1, "Incorrect mirrored world surfaces");
	const auto late = Geometry::build(draws, { Lod::kHigh, &white, false, false, true, true }, {});
	check(late && late->surfaces.surface_offsets == std::vector<uint32_t>{ 0, 0, 0, 0 } &&
		late->surfaces.surface_offsets == scene->surfaces.surface_offsets && late->vertices == scene->vertices &&
		late->surfaces.triangles.size() == 6 && late->instances.empty(), "Late material extraction diverged");

	auto moved = identity;
	moved.m03 = 3;
	moved.m00 = moved.m11 = 0;
	moved.m01 = -2;
	moved.m10 = 1;
	check(scene->wide_draws[0].canPreserveTopology(moved), "Ordinary motion should reuse the BLAS");
	check(!scene->wide_draws[0].canPreserveTopology(scaled) && !scene->wide_draws[1].canPreserveTopology(identity),
		"A topology-changing scale was accepted for a transform-only update");
	scaled.m03 = 1;
	check(scene->wide_draws[1].canPreserveTopology(scaled), "Translation should preserve the filtered index stream");

	asset::MeshLods lods{};
	lods[0].indices = { 0, 3, 2 };
	mesh.source_lods = &lods;
	const auto low = Geometry::build(one, { Lod::kLow, nullptr, true, true, false, true }, {});
	check(low && low->blas_builds.at(0).indices == std::vector<uint32_t>{ 0, 3, 2 }, "Missing LOD did not use the finer level");
	draw.world.m00 = 0;
	check(!Geometry::build(one, native, {}), "Accepted singular transform");
	draw.world = identity;
	draw.world.m30 = 1;
	check(!Geometry::build(one, native, {}), "Accepted non-affine transform");
	draw.world = identity;
	draw.world.m03 = std::numeric_limits<float>::infinity();
	check(!Geometry::build(one, native, {}), "Accepted non-finite translation");
	draw.world = identity;
	source.indices = { 0, 1, 4 };
	check(!Geometry::build(one, native, {}), "Accepted an invalid index");
	source.indices = { 0, 0, 0 };
	const auto empty = Geometry::build(one, native, {});
	check(empty && empty->instances.empty() && empty->blas_builds.empty() && empty->vertices.empty(), "Degenerate draw created an instance");
}

}  // namespace


int main()
try
{
	checkInstances();
	checkTransformFiltering();
	std::puts("PASS DXR mesh extraction, BLAS sharing, remaps, LODs, transform bounds and late surfaces (CPU only)");
	return 0;
}
catch (const std::exception& error)
{
	std::fprintf(stderr, "%s\n", error.what());
	return 1;
}
