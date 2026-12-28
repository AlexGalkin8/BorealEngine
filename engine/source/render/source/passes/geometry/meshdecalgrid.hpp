#pragma once

#include "../../../../../shaders/shared/mesh_decals.hlsli"
#include "../../../../../shaders/shared/material.hlsli"

#include <cstdint>
#include <span>
#include <vector>


namespace asset {
struct LoadedMeshData;
}  // namespace asset


namespace render {

struct MeshDecalSource
{
	const asset::LoadedMeshData& mesh;
	const MaterialConstants& material;
	math::Matrix4x4 world;
	uint32_t texture_index;
	bool mirrored;
};


// One binding is one ordered layer. Grid entries reference its original LOD0 triangles.
struct MeshDecalGrid
{
	std::vector<MeshDecalCell> cells;
	std::vector<uint32_t> references;
	std::vector<MeshDecalTriangle> triangles;
	uint32_t large_count = 0;
};

bool buildMeshDecalGrid(std::span<const MeshDecalSource> sources, MeshDecalGrid& grid);

}  // namespace render
