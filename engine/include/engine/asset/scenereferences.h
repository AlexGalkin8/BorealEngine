#pragma once

#include <engine/asset/assetregistry.h>


namespace asset {

template<typename Json>
bool hasSceneReferences(const Json& document)
{
	if (document.contains("environment_id"))
	{
		return true;
	}
	for (const auto* key : { "terrain_material", "terrain_cover", "foliage" })
	{
		if (document.contains(key) && document[key].contains("asset_id"))
		{
			return true;
		}
	}
	if (document.contains("models") && document["models"].is_array())
	{
		for (const auto& entry : document["models"])
		{
			if (entry.contains("asset_id"))
			{
				return true;
			}
		}
	}
	return false;
}


// Convert stable source references to the paths expected by existing importers.
// Runtime and Deploy share this code. Paths are hints only when an ID exists.
template<typename Json>
bool resolveSceneReferences(Json& document, const std::filesystem::path& root, std::string& error, bool strip_ids = false)
{
	AssetRegistry registry;
	bool scanned = false;
	const auto resolve = [&](Json& entry, const char* key, const char* target, EAssetType type, bool absolute)
	{
		auto field = entry.find(key);
		if (field == entry.end())
		{
			return true;
		}
		if (!scanned)
		{
			registry.scan(root, EScanMode::kReadOnly, false);
			scanned = true;
		}
		const auto id = field->is_string() ? Guid::parse(field->template get_ref<const std::string&>()) : std::nullopt;
		const auto* record = id ? registry.find(*id) : nullptr;
		if (!record || record->metadata.type != type)
		{
			error = std::string("Missing, ambiguous or incompatible ") + key + " " + field->dump();
			if (!registry.diagnostics().empty())
			{
				error += ". " + registry.diagnostics().front();
			}
			return false;
		}
		entry[target] = assetPathText(absolute ? registry.root() / record->relative_path : record->relative_path);
		if (strip_ids)
		{
			entry.erase(key);
		}
		return true;
	};

	if (!resolve(document, "environment_id", "environment", EAssetType::kTexture, false))
	{
		return false;
	}
	for (const auto* layer : { "terrain_material", "terrain_cover", "foliage" })
	{
		auto it = document.find(layer);
		if (it != document.end() && !resolve(*it, "asset_id", "asset", EAssetType::kModel, false))
		{
			return false;
		}
	}
	const auto models = document.find("models");
	if (models != document.end() && models->is_array())
	{
		for (auto& entry : *models)
		{
			if (!resolve(entry, "asset_id", "path", EAssetType::kModel, true))
			{
				return false;
			}
		}
	}
	return true;
}

}  // namespace asset
