#include "../source/assetfiles.hpp"
#include "../source/modelimport.hpp"
#include "../source/assetpreview.hpp"
#include "../source/levelstorage.h"

#include <engine/asset/materialasset.h>
#include <engine/asset/sceneasset.h>
#include <engine/scene/actor.h>
#include <engine/scene/sceneformat.h>
#include <engine/platform/input.h>
#include <engine/scene/foliage.h>
#include <engine/scene/scene.h>
#include <engine/scene/sceneloader.h>
#include <engine/scene/sceneproducts.h>
#include <engine/asset/scenegeometry.h>
#include <engine/scene/resourcemanager.h>

#include <json.hpp>
#include <algorithm>
#include <fstream>
#include <cstdio>
#include <cstdlib>


namespace fs = std::filesystem;

static void require(bool ok, const char* action)
{
	if (!ok)
	{
		std::fprintf(stderr, "FAILED: %s\n", action);
		std::exit(1);
	}
}


static void checkFileOperations(const fs::path& root)
{
	using Op = editor::EAssetOperation;
	editor::AssetFileIndex index;
	index.scan(root, asset::EScanMode::kReadOnly);
	fs::path recovery;
	const auto change = [&](Op op, fs::path source, fs::path destination, bool expected)
	{
		const auto error = editor::changeAssetFile(index, op, source, destination, recovery);
		if (error.empty() != expected) std::fprintf(stderr, "%s -> %s: %s\n", source.string().c_str(), destination.string().c_str(), error.c_str());
		require(error.empty() == expected, "file operation");
		if (expected) index.scan(root, asset::EScanMode::kReadOnly);
	};
	change(Op::kNewFolder, {}, "Library", true);
	change(Op::kNewFolder, {}, "../Outside", false);
	change(Op::kNewFolder, {}, "nul", false);
	change(Op::kNewFolder, {}, "Content.PAK", false);
	change(Op::kNewFolder, {}, ".pak-required", false);
	change(Op::kNewFolder, {}, "library", false);
	change(Op::kMove, "Library", "Library/Nested", false);
	change(Op::kTrash, "scenes", {}, false);
	require(!index.registry.textureProducts().empty(), "texture fixture");
	change(Op::kTrash, index.registry.textureProducts().begin()->second, {}, false);
	change(Op::kTrash, index.registry.meshProducts().begin()->second, {}, false);
	for (const auto& [id, path] : index.registry.materialProducts())
	{
		asset::LoadedModelData model;
		require(asset::loadMaterialAsset(index.registry, id, model) && model.materials.size() == 1 &&
			model.materials.front().material_index == 0, "standalone material slot");
	}
	const auto [mesh_id, model] = *index.registry.meshProducts().begin();
	change(Op::kMove, model, "Library" / model.filename(), true);
	change(Op::kRename, "Library" / model.filename(), "Library/Display.bmesh", true);
	change(Op::kRename, "Library", "Renamed", true);
	require(index.registry.meshProducts().at(mesh_id) == "Renamed/Display.bmesh", "preserve mesh ID");
	require(scene::SceneLoader::loadFromFile("test_pbr_material", asset::assetPathText(root)) != nullptr, "load with renamed mesh");
	const auto preview = [&](const fs::path& path, asset::EAssetType type)
	{
		const auto pixels = editor::preview::build(index.registry, path, type);
		require(pixels.size() == editor::preview::kSide * editor::preview::kSide &&
			std::ranges::any_of(pixels, [](uint32_t pixel) { return pixel != 0; }), "non-empty thumbnail");
	};
	preview("Renamed/Display.bmesh", asset::EAssetType::kModel);
	preview("scenes/test_pbr_material.bscene", asset::EAssetType::kScene);
	preview(index.registry.meshProducts().begin()->second, asset::EAssetType::kModel);
	preview(index.registry.materialProducts().begin()->second, asset::EAssetType::kMaterial);
	preview(index.registry.textureProducts().begin()->second, asset::EAssetType::kTexture);
	std::puts("Level, mesh, material and texture thumbnails passed.");
	change(Op::kTrash, "Renamed", {}, false);
	change(Op::kRename, "Renamed/Display.bmesh", "Renamed/Display.btex", false);
	change(Op::kMove, "Renamed/Display.bmesh", model, true);
	change(Op::kTrash, "Renamed", {}, true);
	require(fs::is_directory(recovery) && !fs::exists(root / "Renamed"), "recoverable folder deletion");
	std::puts("Asset Browser file operations passed.");
}


class TestInput final : public platform::IInput
{
public:
	void update() override {}
	bool isKeyDown(platform::EKey) const override { return false; }
	bool isKeyPressed(platform::EKey) const override { return false; }
	bool isKeyReleased(platform::EKey) const override { return false; }
	void getMouseDelta(float& x, float& y) const override { x = y = 0; }
	bool getMousePosition(float&, float&) const override { return false; }
	std::span<const platform::LeftMouseButtonEvent> getLeftMouseButtonEvents() const override { return {}; }
	float getMouseWheel() const override { return 0; }
	std::u16string_view getTextInput() const override { return {}; }
	void setMouseLookEnabled(bool) override {}
	bool isActionDown(const std::string&) const override { return false; }
	bool isActionPressed(const std::string&) const override { return false; }
	bool isActionReleased(const std::string&) const override { return false; }
	const platform::FpsCameraSettings& getFpsCameraSettings() const override { return settings_; }
private:
	platform::FpsCameraSettings settings_;
};


static void checkIdentities(const fs::path& path, scene::Scene& level)
{
	const auto& actor = level.getStaticMeshActors().front();
	const auto original = actor->getIdentity();
	const auto copy = actor->duplicate();
	require(copy && original.object_id.isValid() && original.component_id.isValid() &&
		copy->getObjectId() != original.object_id && copy->getMeshRenderer().getComponentId() != original.component_id,
		"new placement has independent IDs");
	for (const auto& point : level.getPointLights()) level.removeLight(point.identity);
	const scene::PointLight one, two;
	const scene::AreaLight panel;
	const auto first = one.identity;
	const auto second = two.identity;
	const auto area = panel.identity;
	require(level.insertLight(one) && level.insertLight(two, 0) && level.insertLight(panel), "standalone light components");

	TestInput input;
	const auto play = level.clone(input);
	require(play && play->getStaticMeshActors().front()->getIdentity() == original &&
		play->getPointLights().front().identity == second && play->getAreaLights().back().identity == area,
		"Play retains object and component IDs");

	auto layout = editor::loadOutlinerLayout(path, level);
	std::string error;
	require(editor::saveLevel(path, level, layout, error), "persist IDs on level save");
	const auto saved = asset::readSceneAsset(path);
	require(saved.has_value(), "read IDs");
	auto document = nlohmann::json::from_cbor(saved->document);
	auto& settings = document.at("settings");
	auto& mesh = settings.at("models").at(0);
	mesh["actor_name"] = "Renamed";
	auto& lights = settings.at("point_lights");
	std::swap(lights.at(0), lights.at(1));
	require(asset::writeSceneAsset(path, saved->id, nlohmann::json::to_cbor(document), asset::ECompressionPolicy::kMaximum),
		"reorder serialized fixtures");
	const auto reopened = scene::SceneLoader::loadByGuid(saved->id.guid, asset::assetPathText(path.parent_path().parent_path()));
	require(reopened && reopened->getStaticMeshActors().front()->getIdentity() == original &&
		reopened->getStaticMeshActors().front()->getName() == "Renamed" &&
		reopened->getPointLights().at(0).identity == first && reopened->getPointLights().at(1).identity == second &&
		reopened->getAreaLights().back().identity == area, "IDs survive rename, reorder and reload");

	auto& light = lights.at(0);
	light["component_id"] = mesh.at("component_id");
	require(!scene::getSceneFormatError(settings).empty(), "reject shared component ID between light and mesh");
	light.erase("component_id");
	require(!scene::getSceneFormatError(settings).empty(), "reject incomplete IDs");
	light["component_id"] = "invalid";
	require(!scene::getSceneFormatError(settings).empty(), "reject invalid IDs");
	actor->restoreIdentity({ second.object_id, original.component_id });
	const auto previous = asset::readSceneAsset(path);
	require(!editor::saveLevel(path, level, layout, error) && error.find("Duplicate object_id") != std::string::npos &&
		asset::readSceneAsset(path)->document == previous->document, "duplicate IDs must not overwrite a level");
	actor->restoreIdentity(original);
	std::puts("Scene identity, placement, Play, rename, reorder and invalid ID checks passed.");
}


static void checkLamp(const fs::path& path, scene::Scene& level)
{
	const auto root = asset::Guid::generate().value();
	const auto head = asset::Guid::generate().value();
	const auto pole = level.getStaticMeshActors().front();
	const auto housing = pole->duplicate();
	const auto glass = pole->duplicate();
	level.addActor(housing);
	level.addActor(glass);
	scene::PointLight bulb;
	math::Transform pivot;
	pivot.position = { 0, 3, 0 };
	require(level.addGroup({ head, "Head", pivot, {} }) && level.addGroup({ root, "StreetLamp", {}, {} }) &&
		level.setParent(head, root), "child before parent");
	pole->setPosition({ 0, 1, 0 });
	housing->setPosition({ 1, 3, 0 });
	glass->setPosition({ 1, 2.8f, 0 });
	bulb.position = { 1, 2.9f, 0 };
	require(level.insertLight(bulb), "standalone bulb");
	require(level.setParent(pole->getObjectId(), root) && level.setParent(housing->getObjectId(), head) &&
		level.setParent(glass->getObjectId(), head) && level.setParent(bulb.identity.object_id, head), "attach lamp");
	require(!level.setParent(root, head) && !level.setParent(root, root) && !level.removeEmptyGroup(head) &&
		!level.setParent(head, asset::Guid::generate().value()), "reject cycles, missing parent and nonempty deletion");
	const auto nearPosition = [](math::Vector3 a, math::Vector3 b)
	{
		return std::abs(a.x - b.x) + std::abs(a.y - b.y) + std::abs(a.z - b.z) < 0.0001f;
	};
	pivot.rotation = { 0, 1, 0, 0 };
	require(level.setGroupTransform(head, pivot) && nearPosition(housing->getTransform().position, { -1, 3, 0 }) &&
		nearPosition(glass->getTransform().position, { -1, 2.8f, 0 }) && nearPosition(level.getPointLights().front().position, { -1, 2.9f, 0 }) &&
		nearPosition(pole->getTransform().position, { 0, 1, 0 }), "rotate only head and its descendants");
	math::Transform moved;
	moved.position = { 10, 0, 0 };
	moved.scale = { 2, 2, 2 };
	require(level.setGroupTransform(root, moved) && nearPosition(level.getPointLights().front().position, { 8, 5.8f, 0 }) &&
		nearPosition(pole->getTransform().position, { 10, 2, 0 }), "move and scale whole lamp");
	auto local = level.getLocalTransform(head, housing->getTransform());
	require(nearPosition(local.position, { 1, 0, 0 }), "local offset");
	local.position.x = 2;
	housing->setTransform(level.getWorldTransform(head, local));
	require(nearPosition(housing->getTransform().position, { 6, 6, 0 }), "edit local position");
	moved.scale.x = 0;
	require(!level.setGroupTransform(root, moved), "reject singular scale");

	scene::PointLight spot;
	spot.position = { 0.5f, -0.2f, 0 };
	spot.intensity = 12;
	scene::AreaLight panel;
	panel.position = { 0, 0.2f, 0 };
	panel.width = 2.5f;
	const auto* point = housing->addLight(spot);
	const auto* area = housing->addLight(panel);
	require(point && area && point->getOwner() == housing.get() && area->getOwner() == housing.get() &&
		!housing->addLight(spot) && !housing->removeLight(housing->getIdentity().component_id) &&
		housing->getComponents().size() == 3, "one mesh plus both light types");
	require(nearPosition(point->getWorldLight().position, { 5, 5.6f, 0 }) &&
		nearPosition(area->getWorldLight().position, { 6, 6.4f, 0 }), "owner transforms local offsets");
	auto world = point->getWorldLight();
	world.position.x = 4;
	world.intensity = 7;
	require(level.updateLight(world) && nearPosition(point->getLocalLight().position, { 1, -0.2f, 0 }),
		"world edit updates component");
	require(level.getPointLights().size() == 2 && level.getAreaLights().size() == 1, "attach refreshes light list");
	const auto duplicate = housing->duplicate();
	require(duplicate && duplicate->getComponents().size() == 3 &&
		duplicate->getComponent<scene::PointLightComponent>()->getLocalLight().identity.object_id == duplicate->getObjectId() &&
		duplicate->getComponent<scene::PointLightComponent>()->getComponentId() != point->getComponentId() &&
		duplicate->getComponent<scene::AreaLightComponent>()->getComponentId() != area->getComponentId(), "copy gets fresh IDs");

	auto layout = editor::loadOutlinerLayout(path, level);
	std::string error;
	require(editor::saveLevel(path, level, layout, error), "save lamp");
	auto settings = nlohmann::json::from_cbor(asset::readSceneAsset(path)->document).at("settings");
	auto& attached_light = settings.at("point_lights").at(1);
	require(!attached_light.contains("object_id") && !attached_light.contains("parent_id") &&
		attached_light.at("owner_id") == housing->getObjectId().toString(), "attached light has one owner");
	attached_light["owner_id"] = root.toString();
	require(!scene::getSceneFormatError(settings).empty(), "reject non-mesh light owner");
	attached_light["owner_id"] = housing->getObjectId().toString();
	auto repeated = attached_light;
	repeated["component_id"] = asset::Guid::generate().value().toString();
	settings.at("point_lights").push_back(repeated);
	require(!scene::getSceneFormatError(settings).empty(), "reject duplicated component kind");
	settings.at("point_lights").erase(2);
	require(scene::getSceneFormatError(settings).empty(), "valid component graph");
	auto& groups = settings.at("transform_groups");
	groups.at(1)["parent_id"] = head.toString();
	require(!scene::getSceneFormatError(settings).empty(), "reject serialized group cycle");
	groups.at(1).erase("parent_id");
	settings.at("point_lights").at(0)["parent_id"] = asset::Guid::generate().value().toString();
	require(!scene::getSceneFormatError(settings).empty(), "reject orphan light");
	const auto data = asset::assetPathText(path.parent_path().parent_path());
	auto loaded = scene::SceneLoader::loadFromFile("new_level", data);
	require(loaded && loaded->findGroup(head) && loaded->findGroup(head)->parent_id == root &&
		loaded->getStaticMeshActors().at(1)->getParentId() == head && loaded->getPointLights().size() == 2 &&
		loaded->getPointLights().front().parent_id == head, "restore hierarchy by ID");
	TestInput input;
	const auto play = loaded->clone(input);
	require(play && play->setParent(glass->getObjectId(), {}) && play->setGroupTransform(root, {}) &&
		nearPosition(play->getPointLights().front().position, { -1, 2.9f, 0 }) &&
		nearPosition(play->getStaticMeshActors().at(2)->getTransform().position, { 8, 5.6f, 0 }) &&
		nearPosition(loaded->getPointLights().front().position, { 8, 5.8f, 0 }), "Play isolation and keep-world detach");
	require(loaded->getStandalonePointLights().size() == 1 && loaded->getStandaloneAreaLights().empty() &&
		loaded->getPointLights().back().identity == world.identity && loaded->getPointLights().back().intensity == 7 &&
		nearPosition(loaded->getPointLights().back().position, { 4, 5.6f, 0 }) &&
		loaded->getAreaLights().size() == 1 && loaded->getAreaLights().front().width == 2.5f &&
		loaded->getAreaLights().front().identity == area->getLocalLight().identity, "reload components once");
	require(nearPosition(play->getPointLights().back().position, { -3, 2.8f, 0 }) &&
		play->removeLight(world.identity) && play->getPointLights().size() == 1 &&
		play->getAreaLights().size() == 1 && loaded->getPointLights().size() == 2, "remove just one Play component");
	const auto owner = loaded->getStaticMeshActors().at(1);
	loaded->removeActor(owner);
	require(loaded->getPointLights().size() == 1 && loaded->getAreaLights().empty(), "no stale lights");
	loaded->insertStaticMeshActor(owner, 1);
	require(loaded->getPointLights().size() == 2 && loaded->getAreaLights().size() == 1, "restore owner");
	std::puts("StreetLamp mesh, point and area components, transforms, Play, duplication and binary reload passed.");

	const auto folder = path.parent_path().parent_path();
	const fs::path model = "StreetLamp.bmodel";
	require(editor::saveModel(folder, model, level, root, error), error.empty() ? "save lamp model" : "export lamp");
	const auto product = asset::readModelAsset(folder / model);
	require(product && product->schema == 1 && !asset::readSceneAsset(folder / model) && !asset::readModelAsset(path) &&
		!editor::saveModel(folder, model, level, root, error) && asset::inspectModelAsset(folder / model) == product->id,
		"distinct type, schema and overwrite protection");
	const auto definition = nlohmann::json::from_cbor(product->document).at("settings");
	require(definition.size() == 4 && definition.at("models").size() == 3 &&
		!definition.at("models").front().contains("path") && !definition.contains("environment_id") &&
		level.findGroup(root)->world.position.x == 10, "export only the chosen subtree without moving the original");
	asset::AssetRegistry registry;
	require(registry.scan(folder, asset::EScanMode::kReadOnly) && registry.find(product->id.guid) &&
		!registry.find(product->id.guid)->dependencies.empty(), "index model dependencies");
	require(!editor::preview::build(registry, model, asset::EAssetType::kModel).empty(), "assembled lamp preview");
	fs::rename(folder / model, folder / "StreetLampRenamed.bmodel");
	require(registry.scan(folder, asset::EScanMode::kReadOnly), "rescan renamed lamp");
	for (const auto* name : { "street_a", "street_b" })
	{
		const auto target = path.parent_path() / (std::string(name) + ".bscene");
		require(editor::createLevelFile(target, name), "make empty street");
		auto street = scene::SceneLoader::loadFromFile(name, data);
		require(street != nullptr, "open empty street");
		math::Transform location;
		location.position = { 20, 0, 0 };
		const auto first = editor::placeModel(registry, product->id.guid, *street, location, error);
		require(first && first->groups.size() == 2 && first->meshes.size() == 3 && first->groups.front().id != root &&
			nearPosition(street->getPointLights().back().position, { 17, 2.8f, 0 }) &&
			nearPosition(street->getPointLights().front().position, { 19, 2.9f, 0 }), "place root-relative lamp");
		location.position.x = -20;
		const auto second = editor::placeModel(registry, product->id.guid, *street, location, error);
		require(second && first->groups.front().id != second->groups.front().id &&
			first->meshes.front()->getIdentity() != second->meshes.front()->getIdentity() &&
			nearPosition(street->getPointLights().back().position, { -23, 2.8f, 0 }), "independent copies");
		const auto source = first->groups.front().id;
		const auto duplicate = editor::captureModel(*street, source, true);
		require(duplicate && duplicate->groups.size() == 2 && duplicate->groups.front().id != source &&
			duplicate->meshes.front()->getParentId() != first->meshes.front()->getParentId() &&
			duplicate->meshes.front()->getIdentity() != first->meshes.front()->getIdentity() &&
			duplicate->apply(*street), "duplicate full lamp with fresh object and component IDs");
		const auto copy_id = duplicate->groups.front().id;
		require(street->renameGroup(copy_id, "Lamp copy") && street->getPointLights().size() == 6 &&
			street->getAreaLights().size() == 3 && street->findGroup(source)->name != "Lamp copy", "independent lamp name and lights");
		const auto removed = editor::captureModel(*street, copy_id, false);
		removed->undo(*street);
		require(!street->findGroup(copy_id) && removed->apply(*street) &&
			street->findGroup(copy_id)->name == "Lamp copy", "delete and restore complete model");
		removed->undo(*street);
		second->undo(*street);
		require(street->getGroups().size() == 2 && street->getPointLights().size() == 2 &&
			street->getAreaLights().size() == 1 && second->apply(*street), "undo and redo model placement");
		auto outliner = editor::loadOutlinerLayout(target, *street);
		outliner.model_roots = { source, second->groups.front().id };
		for (const auto& id : outliner.model_roots) outliner.model_families[id] = product->id.guid;
		require(editor::saveLevel(target, *street, outliner, error), "persist placed models");
		auto restored = scene::SceneLoader::loadFromFile(name, data);
		require(restored && restored->getStaticMeshActors().size() == 6 && restored->getGroups().size() == 4 &&
			restored->getAreaLights().size() == 2 && restored->getPointLights().size() == 4 &&
			nearPosition(restored->getPointLights().back().position, { -23, 2.8f, 0 }), "reload both lamps");
		const auto layout = editor::loadOutlinerLayout(target, *restored);
		require(layout.model_roots == outliner.model_roots && layout.model_families == outliner.model_families,
			"restore Outliner families without a runtime source dependency");
	}
	const auto before_count = level.getStaticMeshActors().size();
	const auto before_groups = level.getGroups().size();
	const auto missing = folder / "renamed.bmesh";
	fs::rename(missing, missing.string() + ".missing");
	require(!editor::placeModel(registry, product->id.guid, level, {}, error) &&
		level.getStaticMeshActors().size() == before_count && level.getGroups().size() == before_groups,
		"missing dependency leaves the target untouched");
	fs::rename(missing.string() + ".missing", missing);
	auto invalid = nlohmann::json::from_cbor(product->document);
	invalid.at("settings").at("transform_groups").at(1).erase("parent_id");
	const auto bad_id = asset::Guid::generate().value();
	require(asset::writeModelAsset(folder / "invalid.bmodel", { bad_id }, nlohmann::json::to_cbor(invalid)) &&
		registry.scan(folder, asset::EScanMode::kReadOnly) && !editor::placeModel(registry, bad_id, level, {}, error),
		"reject multiple model roots");
	fs::rename(folder / "invalid.bmodel", folder / "invalid.fixture");
	std::puts("StreetLamp.bmodel export, preview, rename, two levels, two copies, undo/redo and reload passed.");
}


static void checkModelImport(const fs::path& folder)
{
	const auto source = folder / "pole.obj";
	std::ofstream(source) << "o Post\nv -1 1 0\nv 1 1 0\nv 0 3 0\nf 1 2 3\n";
	const auto dest = folder / "Pole";
	std::string error;
	const bool imported = editor::importModel(source, dest, { true, true, 2.f, 0 }, error);
	require(imported, error.c_str());
	require(!editor::importModel(source, dest, {}, error), "never overwrite an existing folder");
	asset::AssetRegistry index;
	const auto id = asset::inspectModelAsset(dest / "Pole.bmodel");
	require(id && index.scan(dest, asset::EScanMode::kReadOnly), "index imported products");
	auto resources = scene::ResourceManager::create();
	const auto branch = scene::loadModelBranch(index, id->guid, *resources);
	require(branch && branch->getStaticMeshActors().size() == 1, "load imported model without source");
	const auto& pole = branch->getStaticMeshActors().front();
	require(std::abs(pole->getTransform().scale.x - 2.f) < .001f &&
		std::abs(pole->getTransform().position.y + 2.f) < .001f, "apply scale and base pivot");
	require(editor::importModel(source, folder / "Plain", { false, false, 1.f, 1 }, error), "import geometry only");
	std::puts("Model import, pivot, scale and existing folder checks passed.");
}


static void checkTerrainMaterial(const fs::path& root, const fs::path& level_path, scene::Scene& level)
{
	asset::MaterialAsset product;
	const auto guid = asset::Guid::generate();
	require(guid.has_value(), "create terrain material GUID");
	const asset::AssetId selected{ *guid, 123 };
	product.id = selected;
	const fs::path source = root / "surface.bmat";
	const fs::path moved = root / "relocated.bmat";
	require(asset::writeMaterialAsset(source, product), "create terrain material");
	asset::AssetRegistry registry;
	require(registry.scan(root, asset::EScanMode::kReadOnly), "index terrain material");
	scene::TerrainMaterial material = level.getTerrainMaterial();
	require(editor::prepareTerrainMaterial(registry, selected, level, material) && level.setTerrainMaterial(material), "choose terrain material");
	auto layout = editor::loadOutlinerLayout(level_path, level);
	std::string error;
	require(editor::saveLevel(level_path, level, layout, error), "save selected terrain material");
	fs::rename(source, moved);
	product.id.sub_id = 456;
	require(asset::writeMaterialAsset(source, product), "reuse old material path");
	require(editor::saveLevel(level_path, level, layout, error), "save after material rename");
	const auto reloaded = scene::SceneLoader::loadFromFile("terrain_test", asset::assetPathText(root));
	require(reloaded && scene::terrainMaterialProductId(asset::assetPath(reloaded->getTerrainMaterial().asset_path)) == selected,
		"reloading preserves the selected material ID after path reuse");

	product.id.sub_id = 789;
	product.parameters.alpha_mode = asset::EAlphaMode::kBlend;
	require(asset::writeMaterialAsset(root / "transparent.bmat", product) && registry.scan(root, asset::EScanMode::kReadOnly),
		"index transparent material");
	require(!editor::prepareTerrainMaterial(registry, product.id, level, material) && material == level.getTerrainMaterial(),
		"reject transparent terrain material before assignment");
	std::puts("Terrain material selection, rename, path reuse and alpha validation passed.");
}


int wmain(int argc, wchar_t* argv[])
{
	if (argc != 3) return 1;
	const fs::path root = fs::canonical(argv[1]);
	checkModelImport(root.parent_path());
	checkFileOperations(root);
	const auto data = asset::assetPathText(root);
	const auto path = root / "scenes/test_pbr_material.bscene";
	require(scene::SceneLoader::listSceneNames(data) == std::vector<std::string>{ "test_pbr_material" },
		"flat scene discovery");
	const auto id = asset::inspectSceneAsset(path);
	auto level = scene::SceneLoader::loadFromFile("test_pbr_material", data);
	require(id && level && !level->getStaticMeshActors().empty(), "open level");
	auto layout = editor::loadOutlinerLayout(path, *level);
	const auto unicode = root.parent_path() / L"\u041f\u0440\u043e\u0435\u043a\u0442";
	const fs::path name = L"\u0443\u043b\u0438\u0446\u0430";
	require(editor::createLevelFile(unicode / "scenes" / name / (name.wstring() + L".bscene"),
		asset::assetPathText(name)), "unicode fixture");
	const auto names = scene::SceneLoader::listSceneNames(asset::assetPathText(unicode));
	require(names.size() == 1 && names.front() == asset::assetPathText(name), "unicode scene discovery");
	const auto environment = level->getEnvironmentPath();
	const auto count = level->getStaticMeshActors().size();
	require(count == 52 && layout.model_roots.size() == 51 && layout.model_families.size() == layout.model_roots.size(),
		"material samples are independent placements with a two-part platform");
	std::set<asset::AssetId> products;
	for (const auto& actor : level->getStaticMeshActors())
	{
		const auto& slots = actor->getMeshRenderer().getMeshSlots();
		require(slots.size() == 1 && slots.front().mesh.mesh_product.sub_id && products.insert(slots.front().mesh.mesh_product).second &&
			layout.model_families.contains(actor->getParentId()), "unique mesh placed under a model root");
	}
	{
		const auto sky = asset::assetPath(environment);
		std::fstream file(sky, std::ios::binary | std::ios::in | std::ios::out);
		file.seekg(-1, std::ios::end);
		const int byte = file.get();
		require(byte >= 0, "read environment");
		file.seekp(-1, std::ios::end);
		file.put(static_cast<char>(byte ^ 1)).flush();
		asset::AssetRegistry registry;
		const auto product = asset::readSceneAsset(path);
		require(product && registry.scan(root, asset::EScanMode::kReadOnly, false) &&
			!scene::resolveSceneProducts(registry, *product), "reject damaged environment");
		file.seekp(-1, std::ios::end);
		file.put(static_cast<char>(byte));
	}
	level->setExposureEv(1.25f);
	std::string error;
	require(editor::saveLevel(path, *level, layout, error), "save level");
	level = scene::SceneLoader::loadByGuid(id->guid, data);
	require(level && level->getExposureEv() == 1.25f && level->getEnvironmentPath() == environment &&
		level->getStaticMeshActors().size() == count, "round trip settings and scene GUID");

	checkIdentities(path, *level);
	level = scene::SceneLoader::loadByGuid(id->guid, data);
	const auto target = root / "scenes/new_level.bscene";
	require(editor::createLevelFile(target, "new_level"), "create binary level");
	const auto created_id = asset::inspectSceneAsset(target);
	require(created_id && !editor::createLevelFile(target, "new_level") && asset::inspectSceneAsset(target) == created_id,
		"do not overwrite existing level");
	auto second = scene::SceneLoader::loadFromFile("new_level", data);
	require(second != nullptr, "open new level");
	auto empty = editor::loadOutlinerLayout(target, *second);
	fs::rename(path, path.string() + ".deleted");
	asset::AssetRegistry registry;
	require(registry.scan(root, asset::EScanMode::kReadOnly), "index without original scene");
	const auto first_mesh = level->getStaticMeshActors().front()->getMesh().mesh_product;
	const auto mesh_id = std::ranges::find_if(registry.meshProducts(), [&](const auto& item)
	{
		return item.first != first_mesh;
	})->first;
	const auto moved = root / "renamed.bmesh";
	fs::rename(root / registry.meshProducts().at(mesh_id), moved);
	require(registry.scan(root, asset::EScanMode::kReadOnly), "index relocated mesh");
	const auto ref = asset::defaultMeshReference(registry, mesh_id);
	asset::LoadedModelData model;
	require(ref && ref->material && asset::loadSceneMesh(registry, *ref, model) &&
		model.primitives.size() == 1 && model.materials.size() == 1 &&
		model.primitives.front().material_index == 0, "load only selected primitive and its material");
	const auto key = asset::assetPathText(root) + "/cooked/" + ref->key();
	second->getResourceManager().registerCookedModel(key, mesh_id, std::move(model));
	auto placed = scene::SceneLoader::createModelActor(second->getResourceManager(), key, "Placed");
	require(placed != nullptr, "create actor");
	second->addActor(placed);
	second->setEnvironmentPath(environment);
	require(editor::saveLevel(target, *second, empty, error), "save mesh in a new level");
	second = scene::SceneLoader::loadFromFile("new_level", data);
	require(second && second->getStaticMeshActors().size() == 1 && second->getEnvironmentPath() == environment,
		"reopen without the original scene");
	const auto before = asset::readSceneAsset(target);
	scene::SceneFiles files;
	require(before && scene::resolveSceneProducts(registry, *before, &files) && files.contains("renamed.bmesh") &&
		std::ranges::count_if(files, [](const auto& file) { return file.extension() == ".bmesh"; }) == 1,
		"only the placed primitive is required");
	const auto restored = nlohmann::json::from_cbor(before->document);
	require(restored.at("library").empty() && restored.at("settings").at("models").at(0).at("mesh_id") == mesh_id.sub_id,
		"standalone scene does not embed the source hierarchy");
	auto edited = editor::loadOutlinerLayout(target, *second);
	fs::rename(moved, moved.string() + ".missing");
	require(!editor::saveLevel(target, *second, edited, error) && before && asset::readSceneAsset(target)->document == before->document,
		"missing mesh must not overwrite the level");
	fs::rename(moved.string() + ".missing", moved);
	const auto file = root / registry.materialProducts().at({ mesh_id.guid, ref->material });
	fs::rename(file, file.string() + ".missing");
	require(!editor::saveLevel(target, *second, edited, error) && before && asset::readSceneAsset(target)->document == before->document,
		"missing material must not overwrite the level");
	fs::rename(file.string() + ".missing", file);
	checkLamp(target, *second);
	// Both references share a source GUID but must resolve to different geometry.
	fs::rename(path.string() + ".deleted", path);
	auto mixed_layout = editor::loadOutlinerLayout(path, *level);
	asset::LoadedModelData direct;
	require(asset::loadSceneMesh(registry, *ref, direct), "load standalone primitive alongside hierarchy");
	level->getResourceManager().registerCookedModel(key, mesh_id, std::move(direct));
	auto extra = scene::SceneLoader::createModelActor(level->getResourceManager(), key, "Extra");
	require(extra != nullptr, "add primitive alongside hierarchy");
	level->addActor(extra);
	require(editor::saveLevel(path, *level, mixed_layout, error), "save mixed level");
	auto mixed = scene::SceneLoader::loadFromFile("test_pbr_material", data);
	require(mixed && mixed->getStaticMeshActors().size() == count + 1 &&
		mixed->getStaticMeshActors().front()->getMesh().mesh_product == first_mesh &&
		mixed->getStaticMeshActors().back()->getMesh().mesh_product == mesh_id &&
		mixed->getStaticMeshActors().back()->getMeshRenderer().getMeshSlots().size() == 1, "distinct geometry after reload");
	const auto restored_layout = editor::loadOutlinerLayout(path, *mixed);
	require(restored_layout.model_roots == layout.model_roots && restored_layout.model_families == layout.model_families,
		"model families survive adding a standalone mesh");
	const auto terrain_root = fs::canonical(argv[2]);
	const auto terrain_path = terrain_root / "scenes/terrain_test/terrain_test.bscene";
	auto product = asset::readSceneAsset(terrain_path);
	asset::AssetRegistry terrain_registry;
	require(product && terrain_registry.scan(terrain_root, asset::EScanMode::kReadOnly), "terrain index");
	auto document = nlohmann::json::from_cbor(product->document);
	auto& settings = document.at("settings");
	settings["terrain_cover"]["asset_id"] = settings.at("terrain_material").at("asset_id");
	settings["terrain_cover"]["material_id"] = 0xffffffffu;
	product->document = nlohmann::json::to_cbor(document);
	require(!scene::resolveSceneProducts(terrain_registry, *product), "reject missing second layer slot");
	auto terrain = scene::SceneLoader::loadFromFile("terrain_test", asset::assetPathText(terrain_root));
	require(terrain && terrain->getTerrain() && terrain->getFoliage(), "terrain and grass");
	auto terrain_layout = editor::loadOutlinerLayout(terrain_path, *terrain);
	require(editor::saveLevel(terrain_path, *terrain, terrain_layout, error), "save terrain layers");
	terrain = scene::SceneLoader::loadFromFile("terrain_test", asset::assetPathText(terrain_root));
	require(terrain && terrain->getFoliage() && terrain->getFoliage()->model &&
		!terrain->getTerrainMaterial().asset_path.empty() && !terrain->getTerrainCover().asset_path.empty(), "reload binary terrain layers");
	checkTerrainMaterial(terrain_root, terrain_path, *terrain);
	std::puts("Binary level edit, create, place, save, reload and missing dependency protection passed.");
	return 0;
}
