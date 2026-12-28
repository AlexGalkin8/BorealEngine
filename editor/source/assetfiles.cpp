#include "assetfiles.hpp"

#include <engine/asset/materialasset.h>
#include <engine/asset/sceneasset.h>

#include <algorithm>
#include <windows.h>


namespace editor {

namespace fs = std::filesystem;

namespace {

bool validName(const fs::path& part)
{
	const auto& name = part.native();
	if (!_wcsicmp(name.c_str(), L"content.pak") || !_wcsicmp(name.c_str(), L".pak-required")) return false;
	if (name.empty() || name.back() == L'.' || name.back() == L' ' ||
		name.find_first_of(L"<>:\"/\\|?*") != name.npos ||
		std::ranges::any_of(name, [](wchar_t c) { return c < 32; })) return false;

	auto stem = name.substr(0, name.find(L'.'));
	stem.erase(stem.find_last_not_of(L' ') + 1);
	for (const auto* device : { L"CON", L"PRN", L"AUX", L"NUL", L"CONIN$", L"CONOUT$" })
	{
		if (!_wcsicmp(stem.c_str(), device)) return false;
	}
	return stem.size() != 4 || (_wcsnicmp(stem.c_str(), L"COM", 3) && _wcsnicmp(stem.c_str(), L"LPT", 3)) ||
		!wcschr(L"0123456789\u00b9\u00b2\u00b3", stem.back());
}


bool safePath(const fs::path& root, const fs::path& relative)
{
	if (relative.empty() || relative.has_root_path()) return false;
	auto path = root;
	for (const auto& part : relative)
	{
		if (!validName(part)) return false;
		path /= part;
		const DWORD attributes = GetFileAttributesW(path.c_str());
		if (attributes == INVALID_FILE_ATTRIBUTES) return GetLastError() == ERROR_FILE_NOT_FOUND && path == root / relative;
		if (attributes & FILE_ATTRIBUTE_REPARSE_POINT) return false;
	}
	return true;
}


bool contains(const fs::path& folder, const fs::path& path)
{
	return std::mismatch(folder.begin(), folder.end(), path.begin(), path.end()).first == folder.end();
}


std::string checkReferences(const AssetFileIndex& index, const fs::path& source)
{
	for (const auto& [guid, record] : index.registry.records())
	{
		if (record.metadata.type == asset::EAssetType::kScene)
		{
			const auto scene = asset::readSceneAsset(index.registry.root() / record.relative_path);
			if (!scene) return "Cannot verify references in a legacy level.";
		}
		for (const auto& dependency : record.dependencies)
		{
			if (contains(source, dependency) && !contains(source, record.relative_path))
				return "Used by " + asset::assetPathText(record.relative_path);
		}
	}
	for (const auto& [id, path] : index.registry.materialProducts())
	{
		if (contains(source, path)) continue;
		const auto material = asset::readMaterialAsset(index.registry.root() / path);
		if (!material) return "Cannot verify " + asset::assetPathText(path);
		for (const auto& ref : material->textures)
		{
			if (!ref.isValid()) continue;
			const auto texture = index.registry.textureProducts().find(ref);
			const auto* record = index.registry.find(ref.guid);
			if ((ref.sub_id && texture != index.registry.textureProducts().end() && contains(source, texture->second)) ||
				(!ref.sub_id && record && contains(source, record->relative_path)))
				return "Used by " + asset::assetPathText(path);
		}
	}
	return {};
}

}  // namespace


bool validNewAssetPath(const fs::path& root, const fs::path& relative)
{
	std::error_code error;
	return safePath(root, relative) && !fs::exists(root / relative, error) && !error;
}


void AssetFileIndex::scan(const fs::path& root, asset::EScanMode mode)
{
	registry.scan(root, mode);
	folders.clear();
	files.clear();
	if (registry.root().empty() || asset::Package::required(registry.root())) return;
	folders.emplace();
	for (fs::recursive_directory_iterator it(registry.root()), end; it != end; ++it)
	{
		if (GetFileAttributesW(it->path().c_str()) & FILE_ATTRIBUTE_REPARSE_POINT)
		{
			it.disable_recursion_pending();
			continue;
		}
		if (it->is_directory()) folders.insert(it->path().lexically_relative(registry.root()));
	}
	for (const auto& [guid, record] : registry.records())
	{
		const auto ext = record.relative_path.extension();
		if (!_wcsicmp(ext.c_str(), L".btex") || !_wcsicmp(ext.c_str(), L".bmodel"))
			files.emplace(record.relative_path, asset::AssetId{ guid });
	}
	for (const auto* products : { &registry.meshProducts(), &registry.materialProducts(), &registry.textureProducts() })
		for (const auto& [id, path] : *products) files.emplace(path, id);
}


std::string changeAssetFile(const AssetFileIndex& index, EAssetOperation operation, const fs::path& source,
	const fs::path& destination, fs::path& recovery_path)
try
{
	recovery_path.clear();
	const auto& root = index.registry.root();
	if (index.folders.empty() || asset::Package::required(root) ||
		(GetFileAttributesW(root.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT)) return "Project is read-only.";

	const bool trash = operation == EAssetOperation::kTrash;
	if (!trash)
	{
		if (!index.folders.contains(destination.parent_path()) || !safePath(root, destination))
			return "Choose an existing project folder and a valid name.";
		const bool case_change = operation == EAssetOperation::kRename && source != destination &&
			source.parent_path() == destination.parent_path() && !_wcsicmp(source.filename().c_str(), destination.filename().c_str());
		if (!case_change && fs::exists(root / destination)) return "That name is already in use.";
		if (operation == EAssetOperation::kNewFolder)
			return fs::create_directory(root / destination) ? "" : "Could not create the folder.";
	}
	const bool folder = index.folders.contains(source);
	if (source.empty() || !safePath(root, source) || (!folder && !index.files.contains(source)))
		return "Only binary assets and their folders can be changed. Levels and source files are protected.";
	if (!trash && ((!folder && destination.extension() != source.extension()) || contains(source, destination)))
		return "Keep the original extension and choose a destination outside the selected folder.";

	// Recheck identity and references at confirmation, including changes made outside Editor.
	AssetFileIndex current;
	current.scan(root, asset::EScanMode::kReadOnly);
	if (!current.registry.diagnostics().empty()) return "Resolve import issues before changing assets.";
	if (folder != current.folders.contains(source)) return "Folder changed. Refresh the browser.";
	const auto check = [&](const fs::path& path)
	{
		const auto relative = path.lexically_relative(root);
		if (!safePath(root, relative)) return false;
		if (fs::is_directory(path)) return index.folders.contains(relative);
		return index.files.contains(relative) && current.files.contains(relative) &&
			index.files.at(relative) == current.files.at(relative) && !fs::exists(path.wstring() + L".meta");
	};
	if (!check(root / source)) return "Asset changed or has source metadata. Refresh the browser.";
	if (folder)
	{
		for (const auto& entry : fs::recursive_directory_iterator(root / source))
		{
			if (!check(entry.path())) return "Protected or unknown content: " + asset::assetPathText(entry.path().filename());
		}
		for (const auto& [path, id] : index.files)
			if (contains(source, path) && !current.files.contains(path)) return "Folder changed. Refresh the browser.";
	}
	auto target = root / destination;
	if (trash)
	{
		const auto issue = checkReferences(current, source);
		if (!issue.empty()) return issue;
		const auto guid = asset::Guid::generate();
		if (!guid) return "Cannot allocate a recovery folder.";
		const auto bin = root.parent_path() / ".asset-trash";
		fs::create_directory(bin);
		if (GetFileAttributesW(bin.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT) return "Unsafe recovery folder.";
		const auto slot = bin / guid->toString();
		if (!fs::create_directory(slot)) return "Cannot create a recovery folder.";
		target = slot / source;
		fs::create_directories(target.parent_path());
	}
	// Unlike filesystem::rename, MoveFileW never replaces a competing destination.
	if (!MoveFileW((root / source).c_str(), target.c_str()))
		return "Move failed. Check permissions, open files and destination name.";
	if (trash) recovery_path = target;
	return {};
}
catch (const std::exception& error)
{
	return error.what();
}

}  // namespace editor
