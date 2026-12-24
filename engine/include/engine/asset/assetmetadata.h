#pragma once

#include <engine/asset/assetid.h>

#include <filesystem>


namespace asset {

enum class EAssetType : uint8_t
{
	kUnknown,
	kModel,
	kTexture,
	kMaterial,
	kScene,
};

struct AssetMetadata
{
	static constexpr uint32_t kFormatVersion = 1;

	Guid guid;
	EAssetType type = EAssetType::kUnknown;
	// The importer owns the schema of this JSON object.
	std::string import_settings_json = "{}";
};

// Both operations take the source file path. Only the second may create a sidecar.
std::optional<AssetMetadata> readAssetMetadata(const std::filesystem::path& source, std::string& error);
std::optional<AssetMetadata> getOrCreateAssetMetadata(const std::filesystem::path& source, EAssetType type, std::string& error);

}  // namespace asset
