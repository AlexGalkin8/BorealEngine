#include "scenecooker.hpp"

#include "materialcooker.hpp"
#include "../third_party/tinygltf/source/json.hpp"

#include <engine/asset/scenereferences.h>
#include <set>
#include <engine/scene/sceneformat.h>

#include <cstdio>
#include <fstream>


namespace {

using Json = nlohmann::json;
namespace fs = std::filesystem;
constexpr auto kPolicy = asset::ECompressionPolicy::kMaximum;


Json matrix(const math::Matrix4x4& value)
{
	auto data = Json::array();
	for (uint32_t row = 0; row < 4; ++row)
	{
		for (uint32_t col = 0; col < 4; ++col) data.push_back(value[row][col]);
	}
	return data;
}


bool cookHierarchy(Json& library, const fs::path& path, asset::Guid guid, const fs::path& output, asset::ECompressionPolicy policy)
{
	auto imported = asset::AssetManager::prepareModel({ guid }, asset::assetPathText(path));
	const auto products = asset::indexModelProducts(imported.model);
	const auto& model = *imported.model.data;
	if (!cookMeshes(output, policy, imported, products) || !cookMaterials(path, output, policy, imported, products)) return false;
	std::vector<uint32_t> meshes(model.primitives.size());
	for (const auto& [id, mesh] : products.meshes)
	{
		meshes[mesh.data.get() - model.primitives.data()] = id.sub_id;
	}
	std::vector<uint32_t> materials(model.materials.size());
	for (const auto& [id, material] : products.materials)
	{
		materials[material.data.get() - model.materials.data()] = id.sub_id;
	}
	Json record = { { "meshes", meshes }, { "materials", materials }, { "use_nodes", model.use_node_transforms_by_default },
		{ "nodes", Json::array() }, { "instances", Json::array() } };
	for (const auto& node : model.nodes)
	{
		record["nodes"].push_back({ node.name, node.parent_index, node.mesh_indices, matrix(node.local_transform) });
	}
	for (const auto& instance : model.mesh_instances)
	{
		record["instances"].push_back({ instance.mesh_index, instance.node_index, matrix(instance.transform) });
	}
	library[guid.toString()] = std::move(record);
	return true;
}

}  // namespace


bool cookSceneAsset(const fs::path& root, const fs::path& name, const fs::path& output)
{
	if (name.empty() || name != name.filename() || name == "." || name == "..") return false;
	const auto input = root / "scenes" / name / (name.wstring() + L".json");
	std::ifstream stream(input, std::ios::binary);
	auto scene = Json::parse(stream, nullptr, false);
	std::string error = scene::getSceneFormatError(scene);
	if (!error.empty() || !scene.contains("models") || !scene["models"].is_array() ||
		 !asset::resolveSceneReferences(scene, root, error))
	{
		std::fprintf(stderr, "Expected a valid GUID scene. %s\n", error.c_str());
		return false;
	}
	const auto meta = asset::readAssetMetadata(input, error);
	if (!meta || meta->type != asset::EAssetType::kScene) return false;
	const auto products = output / "products";
	std::set<asset::Guid> models;
	Json library = Json::object();
	for (auto& entry : scene["models"])
	{
		if (!entry.is_object() || !entry.contains("asset_id") || !entry.contains("path")) return false;
		const auto key = entry.at("asset_id").get<std::string>();
		const auto guid = asset::Guid::parse(key);
		if (!guid || (models.insert(*guid).second &&
			!cookHierarchy(library, asset::assetPath(entry.at("path").get<std::string>()), *guid, products, kPolicy))) return false;
		entry.erase("path");
		entry.erase("name");
	}
	for (const auto* layer : { "terrain_material", "terrain_cover", "foliage" })
	{
		if (!scene.contains(layer)) continue;
		auto& entry = scene[layer];
		if (!entry.is_object() || !entry.contains("asset_id") || !entry.contains("asset")) return false;
		const auto key = entry.at("asset_id").get<std::string>();
		const auto guid = asset::Guid::parse(key);
		if (!guid) return false;
		const auto path = root / asset::assetPath(entry.at("asset").get<std::string>());
		if (std::string_view(layer) == "foliage")
		{
			if (models.insert(*guid).second && !cookHierarchy(library, path, *guid, products, kPolicy)) return false;
		}
		else
		{
			if (!scene.contains("terrain")) return false;
			auto model = asset::AssetManager::importMaterial(asset::assetPathText(path));
			if (model.materials.empty()) return false;
			model.materials.resize(1);
			auto& material = model.materials.front();
			if (material.unlit || material.alpha_mode != asset::EAlphaMode::kOpaque || material.uses_specular_glossiness) return false;
			if (material.name.empty()) material.name = "Terrain";
			auto imported = asset::AssetManager::splitModel({ *guid }, std::move(model));
			const auto indexed = asset::indexModelProducts(imported.model);
			if (indexed.materials.size() != 1 || !cookMaterials(path, products, kPolicy, imported, indexed)) return false;
			entry["material_id"] = indexed.materials.begin()->first.sub_id;
		}
		entry.erase("asset");
	}
	if (scene.contains("environment_id"))
	{
		const auto id = asset::Guid::parse(scene.at("environment_id").get<std::string>());
		const auto path = root / asset::assetPath(scene.at("environment").get<std::string>());
		const auto image = asset::loadHdrImage(asset::assetPathText(path));
		if (!id || !asset::writeEnvironmentAsset(products / (id->toString() + ".btex"), { *id }, image, kPolicy)) return false;
	}
	else if (scene.contains("environment") && scene["environment"] != "" && !scene["environment"].is_null()) return false;
	scene.erase("environment");
	scene.erase("scene_path");
	const auto bytes = Json::to_cbor({ { "settings", scene }, { "library", library } });
	const auto destination = output / "scenes" / (name.wstring() + L".bscene");
	if (!asset::writeSceneAsset(destination, { meta->guid }, bytes, kPolicy)) return false;
	std::printf("Cooked scene %s with %zu models.\n", meta->guid.toString().c_str(), models.size());
	return true;
}
