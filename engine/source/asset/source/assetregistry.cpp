#include <engine/asset/assetregistry.h>
#include <engine/asset/textureasset.h>
#include <engine/asset/meshasset.h>
#include <engine/asset/materialasset.h>
#include <engine/asset/sceneasset.h>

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


bool isCookedTexture(const fs::path& path)
{
	const auto extension = path.extension();
	return _wcsicmp(extension.c_str(), L".btex") == 0 || _wcsicmp(extension.c_str(), L".basset") == 0;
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
	std::set<AssetId> products;
	std::set<Guid> texture_views;
	std::vector<std::pair<fs::path, AssetId>> bindings;
	std::set<AssetId> duplicates_by_id;
	const auto add_product = [&](auto& entries, AssetId id, const fs::path& relative)
	{
		if (!products.insert(id).second)
		{
			duplicates_by_id.insert(id);
			diagnostics_.push_back(assetPathText(relative) + ": Duplicate product ID");
			return;
		}
		entries.emplace(id, relative);
	};
	std::vector<fs::path> paths;
	package_.reset();
	if (Package::required(root_))
	{
		package_ = Package::open(root_ / kPackageName);
		if (!package_)
		{
			diagnostics_.push_back("Cannot open content.pak. Check archive integrity and BOREAL_PAK_KEY_FILE.");
			return false;
		}
		for (const auto& entry : package_->entries())
		{
			paths.push_back(root_ / kPackageName / entry.first);
		}
	}
	else
	{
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
			paths.push_back(path);
		}
	}
	for (const auto& path : paths)
	{
		const fs::path relative = path.lexically_relative(root_);
		std::string error;
		std::optional<AssetMetadata> metadata;
		// Product roots are self-describing. Never create sidecars for cooked assets.
		if (_wcsicmp(relative.extension().c_str(), L".bmat") == 0)
		{
			if (const auto material = readMaterialAsset(path))
			{
				add_product(material_products_, material->id, relative);
				if (collect_dependencies)
				{
					for (const auto& texture : material->textures)
						if (texture.isValid()) bindings.emplace_back(relative, texture);
				}
			}
			else
			{
				diagnostics_.push_back(assetPathText(relative) + ": Invalid material product");
			}
			continue;
		}
		if (_wcsicmp(relative.extension().c_str(), L".bmesh") == 0)
		{
			const auto mesh = inspectMeshAsset(path);
			if (!mesh)
			{
				diagnostics_.push_back(assetPathText(relative) + ": Invalid mesh product");
			}
			else
			{
				add_product(mesh_products_, mesh->id, relative);
			}
			continue;
		}
		const bool model = !_wcsicmp(relative.extension().c_str(), L".bmodel");
		if (model || !_wcsicmp(relative.extension().c_str(), L".bscene"))
		{
			const auto id = model ? inspectModelAsset(path) : inspectSceneAsset(path);
			if (!id)
			{
				diagnostics_.push_back(assetPathText(relative) + ": Invalid model or scene product");
				continue;
			}
			metadata.emplace();
			metadata->type = model ? EAssetType::kModel : EAssetType::kScene;
			metadata->guid = id->guid;
		}
		else if (isCookedTexture(relative))
		{
			const auto info = inspectTextureAsset(path);
			if (info && info->id.sub_id)
			{
				add_product(texture_products_, info->id, relative);
				continue;
			}
			if (collect_dependencies && info) texture_views.insert(info->id.guid);
			const auto id = info ? std::optional{ info->id } : inspectEnvironmentAsset(path);
			if (!id)
			{
				diagnostics_.push_back(assetPathText(relative) + ": Invalid or unsupported standalone texture asset");
				continue;
			}
			metadata.emplace();
			metadata->type = EAssetType::kTexture;
			metadata->guid = id->guid;
		}
		else
		{
			const auto type = classifyAsset(relative);
			if (type == EAssetType::kUnknown)
			{
				continue;
			}
			auto sidecar = path;
			sidecar += ".meta";
			if (mode == EScanMode::kReadOnly && !fs::exists(sidecar, ec))
			{
				continue;
			}
			metadata = mode == EScanMode::kImport ? getOrCreateAssetMetadata(path, type, error) : readAssetMetadata(path, error);
			if (!metadata || metadata->type != type)
			{
				diagnostics_.push_back(assetPathText(relative) + ": " + (error.empty() ? "Unexpected type" : error));
				continue;
			}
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
			material_products_.clear();
			texture_products_.clear();
			mesh_products_.clear();
			records_.clear();
			paths_.clear();
			return false;
		}
	}
	if (ec)
	{
		diagnostics_.push_back("Incomplete scan: " + ec.message());
		material_products_.clear();
		texture_products_.clear();
		mesh_products_.clear();
		records_.clear();
		paths_.clear();
		return false;
	}
	for (AssetId id : duplicates_by_id)
	{
		material_products_.erase(id);
		texture_products_.erase(id);
		mesh_products_.erase(id);
	}
	for (Guid guid : duplicates)
	{
		paths_.erase(records_.at(guid).relative_path);
		records_.erase(guid);
	}
	if (collect_dependencies)
	{
		for (const auto& [path, id] : bindings)
		{
			const bool found = id.sub_id ? texture_products_.contains(id) :
				texture_views.contains(id.guid) && records_.contains(id.guid);
			if (!found)
			{
				diagnostics_.push_back(assetPathText(path) + ": Missing texture " + id.guid.toString() +
					" / " + std::to_string(id.sub_id));
			}
		}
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
