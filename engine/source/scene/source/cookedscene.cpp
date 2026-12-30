#include "cookedscene.hpp"

#include <engine/asset/scenegeometry.h>
#include <engine/core/utility/log.h>
#include <engine/scene/sceneformat.h>


namespace scene {

using Json = nlohmann::json;


std::optional<CookedScene> readCookedScene(const asset::AssetRegistry& registry, const asset::SceneAsset& product, SceneFiles* files)
{
	Json data = Json::from_cbor(product.document, true, false);
	if (!data.contains("settings") || !data.contains("library")) return {};
	CookedScene result;
	auto& settings = result.settings;
	settings = std::move(data.at("settings"));
	const auto& library = data.at("library");
	if (!library.is_object()) return {};
	std::set<asset::Guid> used;
	const auto geometry = [&](const Json& entry, asset::Guid guid) -> std::string
	{
		const bool single = entry.contains("mesh_id");
		asset::MeshReference ref{ { guid } };
		if (single)
		{
			if (!asset::readProductIndex(entry, "mesh_id", ref.mesh.sub_id) || !ref.mesh.sub_id ||
				!asset::readProductIndex(entry, "material_id", ref.material)) return {};
		}
		const auto relative = "cooked/" + (single ? ref.key() : guid.toString());
		auto [it, inserted] = result.models.try_emplace(asset::assetPathText(registry.root()) + "/" + relative);
		if (!inserted) return relative;
		if (single)
		{
			if (!asset::loadSceneMesh(registry, ref, it->second, files)) return {};
		}
		else
		{
			used.insert(guid);
			const auto record = library.find(guid.toString());
			if (record == library.end()) return {};
			if (!asset::decodeSceneHierarchy(registry, { guid, Json::to_cbor(*record) }, it->second, files)) return {};
		}
		return relative;
	};
	if (!getSceneFormatError(settings).empty() || !settings.contains("models") || !settings.at("models").is_array() ||
		settings.contains("environment")) return {};
	if (settings.contains("environment_id"))
	{
		const auto id = asset::readProductGuid(settings, "environment_id");
		const auto* record = id ? registry.find(*id) : nullptr;
		if (!record || asset::inspectEnvironmentAsset(registry.root() / record->relative_path) != asset::AssetId{ *id })
		{
			LOG_ERROR("Assets", "Missing or invalid environment for scene {} (GUID {}).", product.id.guid.toString(),
				id ? id->toString() : "invalid");
			return {};
		}
		if (files) files->insert(record->relative_path);
		settings["environment"] = asset::assetPathText(record->relative_path);
	}
	// Scene objects stay independent. Decode a shared material and texture table per source.
	using Bindings = std::map<std::pair<uint32_t, uint32_t>, std::vector<Json*>>;
	std::map<asset::Guid, Bindings> sources;
	for (auto& entry : settings.at("models"))
	{
		if (entry.contains("path") || entry.contains("name") || entry.contains("batch_slot")) return {};
		if (!entry.contains("mesh_id")) continue;
		const auto guid = asset::readProductGuid(entry, "asset_id");
		const auto mesh = entry.at("mesh_id").get<uint32_t>();
		if (!guid || !mesh) return {};
		sources[*guid][{ mesh, entry.at("material_id").get<uint32_t>() }].push_back(&entry);
	}
	for (const auto& [guid, bindings] : sources)
	{
		if (bindings.size() < 2) continue;
		std::vector<asset::MeshReference> refs;
		std::string key;
		for (const auto& [binding, entries] : bindings)
		{
			refs.push_back({ { guid, binding.first }, binding.second });
			key += std::to_string(binding.first) + ":" + std::to_string(binding.second) + ";";
		}
		const auto path = asset::assetPathText(registry.root()) + "/cooked/" + guid.toString() + "." +
			std::to_string(std::hash<std::string>{}(key)) + ".batch";
		if (!asset::loadSceneMeshes(registry, refs, result.models[path], files)) return {};
		size_t slot = 0;
		for (const auto& [binding, entries] : bindings)
		{
			for (auto* entry : entries)
			{
				(*entry)["path"] = path;
				(*entry)["batch_slot"] = slot;
			}
			++slot;
		}
	}
	for (auto& entry : settings.at("models"))
	{
		if (entry.contains("batch_slot")) continue;
		const auto guid = asset::readProductGuid(entry, "asset_id");
		if (!guid || entry.contains("name") || entry.contains("path")) return {};
		const auto relative = geometry(entry, *guid);
		if (relative.empty()) return {};
		entry["path"] = asset::assetPathText(registry.root()) + "/" + relative;
	}
	for (const auto* layer : { "terrain_material", "terrain_cover", "foliage" })
	{
		if (!settings.contains(layer)) continue;
		auto& entry = settings.at(layer);
		const auto guid = asset::readProductGuid(entry, "asset_id");
		if (!guid || entry.contains("asset")) return {};
		const bool foliage = std::string_view(layer) == "foliage";
		uint32_t slot = 0;
		if (!foliage && (!asset::readProductIndex(entry, "material_id", slot) || !slot)) return {};
		const auto relative = foliage ? geometry(entry, *guid) : terrainMaterialProductPath({ *guid, slot });
		if (relative.empty()) return {};
		entry["asset"] = relative;
		if (!foliage)
		{
			if (!settings.contains("terrain")) return {};
			auto& model = result.models[relative];
			if (model.materials.empty() && !asset::loadMaterialAsset(registry, { *guid, slot }, model, files)) return {};
			if (model.materials.empty() || !isTerrainMaterialSupported(model.materials.front())) return {};
		}
	}
	if (used.size() != library.size()) return {};
	return result;
}


bool resolveSceneProducts(const asset::AssetRegistry& registry, const asset::SceneAsset& scene, SceneFiles* files)
{
	const auto cooked = readCookedScene(registry, scene, files);
	if (!cooked) return false;
	if (!cooked->settings.contains("environment")) return true;
	// Validate the HDR payload on save and staging without decoding it twice during runtime loading.
	const auto path = registry.root() / asset::assetPath(cooked->settings.at("environment").get<std::string>());
	return !asset::loadEnvironmentImage(asset::assetPathText(path)).pixels.empty();
}


}  // namespace scene
