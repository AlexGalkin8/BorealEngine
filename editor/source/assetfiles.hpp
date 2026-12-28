#pragma once

#include <engine/asset/assetregistry.h>

#include <set>


namespace editor {

bool validNewAssetPath(const std::filesystem::path& root, const std::filesystem::path& relative);

enum class EAssetOperation
{
	kNewFolder,
	kRename,
	kMove,
	kTrash,
};

struct AssetFileIndex
{
	asset::AssetRegistry registry;
	std::set<std::filesystem::path> folders;
	std::map<std::filesystem::path, asset::AssetId> files;

	void scan(const std::filesystem::path& root, asset::EScanMode mode);
};

// Paths are relative to the data root. Trash keeps the original path outside the asset index.
std::string changeAssetFile(const AssetFileIndex& index, EAssetOperation operation,
	const std::filesystem::path& source, const std::filesystem::path& destination,
	std::filesystem::path& recovery_path);

}  // namespace editor
