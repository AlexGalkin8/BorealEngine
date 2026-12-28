#pragma once

#include <engine/core/asset/package.h>

#include <engine/asset/assetmetadata.h>

#include <map>
#include <vector>


namespace asset {

enum class EScanMode
{
	kReadOnly,
	kImport,
};

struct AssetRecord
{
	AssetMetadata metadata;
	std::filesystem::path relative_path;
	std::vector<std::filesystem::path> dependencies;
	std::vector<Guid> referenced_by;
};

bool isCookedTexture(const std::filesystem::path& path);
EAssetType classifyAsset(const std::filesystem::path& relative_path);
std::string_view translateAssetTypeToString(EAssetType type);
std::filesystem::path assetPath(std::string_view text);
std::string assetPathText(const std::filesystem::path& path);

// A project snapshot. Runtime lookup reads existing sidecars and never writes to the data directory.
class AssetRegistry
{
public:
	bool scan(std::filesystem::path root, EScanMode mode, bool collect_dependencies = true);
	const AssetRecord* find(Guid guid) const;
	const AssetRecord* find(const std::filesystem::path& relative_path) const;
	const auto& materialProducts() const { return material_products_; }
	const auto& textureProducts() const { return texture_products_; }
	const auto& meshProducts() const { return mesh_products_; }
	const auto& records() const { return records_; }
	const auto& diagnostics() const { return diagnostics_; }
	const auto& root() const { return root_; }

private:
	struct PathLess
	{
		bool operator()(const std::filesystem::path& lhs, const std::filesystem::path& rhs) const;
	};

	std::filesystem::path root_;
	std::shared_ptr<const Package> package_;
	std::map<Guid, AssetRecord> records_;
	std::map<AssetId, std::filesystem::path> mesh_products_;
	std::map<AssetId, std::filesystem::path> material_products_;
	std::map<AssetId, std::filesystem::path> texture_products_;
	std::map<std::filesystem::path, Guid, PathLess> paths_;
	std::vector<std::string> diagnostics_;
};

}  // namespace asset
