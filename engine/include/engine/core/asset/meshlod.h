#pragma once

#include <engine/core/asset/assetallocator.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>


namespace asset {

struct LoadedMeshData;
struct LoadedModelData;
struct LoadedPrimitiveData;

inline constexpr size_t kMeshLodCount = 2;
inline constexpr auto kPackagedMeshLodDirectory = "cooked-mesh-lods";

struct MeshLod
{
	AssetVector<uint32_t, EAssetMemoryPool::kMesh> indices;
	// Simplification error estimate in local mesh units.
	float error = 0.0f;
};

using MeshLods = std::array<MeshLod, kMeshLodCount>;

enum class EMeshLodPreparation
{
	kRuntime,
	kCook,
};

bool canPrepareMeshLods(const LoadedModelData& model, const LoadedPrimitiveData& primitive);
bool prepareMeshLods(const LoadedMeshData& mesh, MeshLods& lods, const std::filesystem::path& package_root,
	EMeshLodPreparation preparation = EMeshLodPreparation::kRuntime);

}  // namespace asset
