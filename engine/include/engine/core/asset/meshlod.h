#pragma once

#include <engine/core/asset/assetallocator.h>

#include <array>
#include <cstddef>
#include <cstdint>


namespace asset {

struct LoadedMeshData;
struct LoadedModelData;
struct LoadedPrimitiveData;

inline constexpr size_t kMeshLodCount = 2;

struct MeshLod
{
	AssetVector<uint32_t, EAssetMemoryPool::kMesh> indices;
	// Simplification error estimate in local mesh units.
	float error = 0.0f;
};

using MeshLods = std::array<MeshLod, kMeshLodCount>;

bool canPrepareMeshLods(const LoadedModelData& model, const LoadedPrimitiveData& primitive);
bool prepareMeshLods(const LoadedMeshData& mesh, MeshLods& lods);

}  // namespace asset
