#pragma once

#include <engine/asset/assetid.h>
#include <engine/asset/compression.h>
#include <engine/core/asset/modelloader.h>

#include <filesystem>
#include <optional>


namespace asset {

// A cooked 2D texture contains one view and a complete, tightly packed mip chain.
struct TextureAssetInfo
{
	AssetId id;
	uint32_t width = 0;
	uint32_t height = 0;
	uint32_t mip_count = 0;
	uint32_t channels = 0;
	EMaterialTextureCompression compression = EMaterialTextureCompression::kNone;
	bool srgb = false;
	uint32_t container_version = 0;
	bool has_editor_data = false;
};

struct TextureBuildOptions
{
	ECompressionPolicy policy = ECompressionPolicy::kMaximum;
	// Absent for runtime products. Never persist the host machine's absolute source path.
	std::optional<std::string> editor_metadata;
};

std::optional<std::string> readTextureMetadata(const std::filesystem::path& path, AssetId expected);

std::optional<TextureAssetInfo> inspectTextureAsset(const std::filesystem::path& path);
std::optional<TexturePixels> readTextureMip(const std::filesystem::path& path, AssetId expected, uint32_t level);
std::optional<LoadedTextureData> readTextureAsset(const std::filesystem::path& path, AssetId expected);
bool writeTextureAsset(const std::filesystem::path& path, AssetId id, const LoadedTextureData& texture,
	const TextureBuildOptions& options = {});

}  // namespace asset
