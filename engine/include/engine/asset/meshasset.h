#pragma once

#include <engine/asset/assetid.h>
#include <engine/asset/compression.h>
#include <engine/core/asset/modelloader.h>

#include <filesystem>


namespace asset {

struct MeshAssetInfo
{
	AssetId id;
	uint32_t vertex_count;
	uint32_t index_count;
	int32_t material_index = -1;
};

std::optional<MeshAssetInfo> inspectMeshAsset(const std::filesystem::path& path);
std::optional<LoadedPrimitiveData> readMeshAsset(const std::filesystem::path& path, AssetId expected);
bool writeMeshAsset(const std::filesystem::path& path, AssetId id, const LoadedPrimitiveData& primitive,
	ECompressionPolicy policy = ECompressionPolicy::kMaximum, const MeshLods* prepared = nullptr);

}  // namespace asset
