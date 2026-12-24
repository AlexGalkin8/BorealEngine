#include <engine/asset/assetregistry.h>

#include "dependencies.hpp"

#include <algorithm>
#include <cwctype>
#include <set>

#include <windows.h>


namespace asset {

namespace fs = std::filesystem;

fs::path assetPath(std::string_view text)
{
	return fs::path(std::u8string(text.begin(), text.end()));
}


std::string assetPathText(const fs::path& path)
{
	const auto text = path.generic_u8string();
	return { text.begin(), text.end() };
}


EAssetType classifyAsset(const fs::path& relative_path)
{
	auto extension = relative_path.extension().wstring();
	std::ranges::transform(extension, extension.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
	if (extension == L".gltf" || extension == L".glb" || extension == L".obj" || extension == L".fbx")
	{
		return EAssetType::kModel;
	}
	if (extension == L".hdr" || extension == L".png" || extension == L".jpg" || extension == L".jpeg" || extension == L".tga")
	{
		return EAssetType::kTexture;
	}
	if (extension == L".mtl")
	{
		return EAssetType::kMaterial;
	}
	const auto parent = relative_path.parent_path();
	if (extension == L".json" && parent.parent_path() == L"scenes" && parent.filename() == relative_path.stem())
	{
		return EAssetType::kScene;
	}
	return EAssetType::kUnknown;
}


bool AssetRegistry::PathLess::operator()(const fs::path& lhs, const fs::path& rhs) const
{
	return CompareStringOrdinal(lhs.c_str(), -1, rhs.c_str(), -1, TRUE) == CSTR_LESS_THAN;
}


const AssetRecord* AssetRegistry::find(Guid guid) const
{
	const auto it = records_.find(guid);
	return it != records_.end() ? &it->second : nullptr;
}


const AssetRecord* AssetRegistry::find(const fs::path& relative_path) const
{
	if (relative_path.native().find(L'\0') != std::wstring::npos)
	{
		return nullptr;
	}
	const auto it = paths_.find(relative_path.lexically_normal());
	return it != paths_.end() ? find(it->second) : nullptr;
}


bool AssetRegistry::scan(fs::path root, EScanMode mode, bool collect_dependencies)
{
	*this = {};
	std::error_code ec;
	root_ = fs::canonical(root, ec);
	if (ec || !fs::is_directory(root_, ec))
	{
		diagnostics_.push_back("Cannot open data directory: " + assetPathText(root));
		return false;
	}

	std::set<Guid> duplicates;
	for (fs::recursive_directory_iterator it(root_, ec), end; !ec && it != end; it.increment(ec))
	{
		const fs::path path = it->path();
		if (it->is_symlink(ec) || (GetFileAttributesW(path.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
		{
			it.disable_recursion_pending();
			continue;
		}
		if (!it->is_regular_file(ec))
		{
			continue;
		}
		const fs::path relative = path.lexically_relative(root_);
		const auto type = classifyAsset(relative);
		if (type == EAssetType::kUnknown)
		{
			continue;
		}

		std::string error;
		auto sidecar = path;
		sidecar += ".meta";
		if (mode == EScanMode::kReadOnly && !fs::exists(sidecar, ec))
		{
			continue;
		}
		const auto metadata = mode == EScanMode::kImport ? getOrCreateAssetMetadata(path, type, error) : readAssetMetadata(path, error);
		if (!metadata || metadata->type != type)
		{
			diagnostics_.push_back(assetPathText(relative) + ": " + (error.empty() ? "Unexpected type" : error));
			continue;
		}
		const Guid guid = metadata->guid;
		const auto [record, inserted] = records_.try_emplace(guid, AssetRecord{ *metadata, relative });
		if (!inserted)
		{
			duplicates.insert(guid);
			diagnostics_.push_back("Duplicate GUID " + guid.toString() + ": " + assetPathText(record->second.relative_path)
				+ " and " + assetPathText(relative));
			continue;
		}
		if (!paths_.emplace(relative, guid).second)
		{
			diagnostics_.push_back("Ambiguous asset path: " + assetPathText(relative));
			records_.clear();
			paths_.clear();
			return false;
		}
	}
	if (ec)
	{
		diagnostics_.push_back("Incomplete scan: " + ec.message());
		records_.clear();
		paths_.clear();
		return false;
	}
	for (Guid guid : duplicates)
	{
		paths_.erase(records_.at(guid).relative_path);
		records_.erase(guid);
	}
	if (collect_dependencies)
	{
		for (auto& [guid, record] : records_)
		{
			collectDependencies(*this, record, diagnostics_);
			for (const auto& path : record.dependencies)
			{
				if (const auto dependency = paths_.find(path); dependency != paths_.end())
				{
					records_.at(dependency->second).referenced_by.push_back(guid);
				}
			}
		}
	}
	return diagnostics_.empty();
}

}  // namespace asset
