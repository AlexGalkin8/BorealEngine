#pragma once

#include <engine/asset/assetid.h>
#include <engine/core/asset/modelloader.h>

#include <filesystem>


namespace asset {

// Schema order. Numeric indices into the importing model are never persisted as texture references.
struct MaterialSlot
{
	int32_t LoadedMaterialData::*index;
	bool srgb;
};

inline constexpr MaterialSlot kMaterialSlots[] = {
	{ &LoadedMaterialData::base_color_texture_index, true },
	{ &LoadedMaterialData::emissive_texture_index, true },
	{ &LoadedMaterialData::occlusion_texture_index, false },
	{ &LoadedMaterialData::normal_texture_index, false },
	{ &LoadedMaterialData::metallic_roughness_texture_index, false },
	{ &LoadedMaterialData::specular_glossiness_texture_index, true },
};

struct MaterialAsset
{
	AssetId id;
	LoadedMaterialData parameters;
	std::array<AssetId, std::size(kMaterialSlots)> textures{};
};

std::optional<MaterialAsset> readMaterialAsset(const std::filesystem::path& path);
bool writeMaterialAsset(const std::filesystem::path& path, const MaterialAsset& material);

}  // namespace asset
