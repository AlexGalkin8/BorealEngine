#include "levelstorage.h"
#include "assetfiles.hpp"

#include <engine/asset/scenereferences.h>
#include <engine/asset/scenegeometry.h>
#include <engine/scene/resourcemanager.h>
#include <engine/scene/sceneproducts.h>
#include <engine/core/utility/utility.h>
#include <engine/math/math_utils.h>
#include <engine/scene/scene.h>
#include <engine/scene/sceneformat.h>
#include <engine/scene/camera.h>
#include <engine/scene/foliage.h>
#include <engine/scene/fpscamera.h>
#include <engine/scene/terrain.h>

#define JSON_NOEXCEPTION
#include <json.hpp>

#include <cmath>
#include <fstream>
#include <optional>
#include <span>
#include <utility>

#include <windows.h>


namespace editor
{
namespace
{

using Json = nlohmann::ordered_json;


std::filesystem::path levelDataRoot(const std::filesystem::path& path)
{
	const auto folder = path.parent_path();
	return folder.filename() == "scenes" && path.extension() == ".bscene" ?
		folder.parent_path() : folder.parent_path().parent_path();
}


Json readBinary(const std::filesystem::path& path, asset::AssetId& id)
{
	const auto scene = asset::readSceneAsset(path);
	if (!scene) return nullptr;
	id = scene->id;
	auto data = Json::from_cbor(scene->document, true, false);
	if (!data.is_object() || !data.contains("settings") || !data["settings"].is_object() ||
		!data.contains("library") || !data["library"].is_object()) return nullptr;
	return data;
}


bool writeGeometryReference(Json& entry, const std::filesystem::path& path)
{
	if (path.parent_path().filename() != "cooked") return false;
	if (const auto ref = asset::MeshReference::parse(path.filename()))
	{
		entry["asset_id"] = ref->mesh.guid.toString();
		entry["mesh_id"] = ref->mesh.sub_id;
		entry["material_id"] = ref->material;
		return true;
	}
	const auto guid = asset::Guid::parse(asset::assetPathText(path.filename()));
	if (!guid) return false;
	entry["asset_id"] = guid->toString();
	entry.erase("mesh_id");
	entry.erase("material_id");
	return true;
}


bool saveBinary(const std::filesystem::path& path, asset::AssetId id, Json& settings, const Json& original, std::string& error)
{
	asset::AssetRegistry registry;
	if (!registry.scan(levelDataRoot(path), asset::EScanMode::kReadOnly, false))
	{
		error = "Could not index binary assets. Check missing or duplicate IDs.";
		return false;
	}
	Json library = Json::object();
	const auto retain = [&](const Json& entry)
	{
		if (entry.contains("mesh_id")) return;
		const auto key = entry.value("asset_id", std::string{});
		if (original.at("library").contains(key)) library[key] = original.at("library").at(key);
	};
	for (const auto& entry : settings["models"]) retain(entry);
	if (settings.contains("foliage")) retain(settings["foliage"]);
	settings.erase("environment");
	settings.erase("scene_path");
	for (auto& entry : settings["models"])
	{
		entry.erase("path");
		entry.erase("name");
	}
	for (const auto* layer : { "terrain_material", "terrain_cover", "foliage" })
	{
		if (!settings.contains(layer)) continue;
		auto& entry = settings[layer];
		entry.erase("asset");
	}
	const auto bytes = Json::to_cbor(Json{ { "settings", settings }, { "library", library } });
	if (!scene::resolveSceneProducts(registry, { id, bytes }))
	{
		error = "Unresolved or invalid binary scene dependencies.";
		return false;
	}
	return asset::writeSceneAsset(path, id, bytes, asset::ECompressionPolicy::kMaximum);
}


Json readJson(const std::filesystem::path& path)
{
	std::ifstream input(path, std::ios::binary);
	return Json::parse(input, nullptr, false);
}


bool replaceJson(const std::filesystem::path& path, const Json& document)
{
	std::filesystem::path temporary = path;
	temporary += L".tmp-" + std::to_wstring(GetCurrentProcessId());
	std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
	output << document.dump(2, ' ', false, Json::error_handler_t::replace) << '\n';
	output.close();
	if (output && MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
	{
		return true;
	}

	std::error_code error;
	std::filesystem::remove(temporary, error);
	return false;
}


Json writeVector(const math::Vector3& value)
{
	return Json::array({ value.x, value.y, value.z });
}

std::optional<std::string> getDataRelativePath(const std::filesystem::path& level_path, const std::string& asset_path)
{
	// Binary and legacy levels share the same directory layout.
	std::error_code error;
	const std::filesystem::path data_root = std::filesystem::weakly_canonical(levelDataRoot(level_path), error);
	if (error)
	{
		return std::nullopt;
	}
	const std::filesystem::path source(utility::translateStringToWString(asset_path));
	const std::filesystem::path asset = std::filesystem::weakly_canonical(source, error);
	if (error)
	{
		return std::nullopt;
	}

	const std::filesystem::path relative = asset.lexically_relative(data_root);
	if (relative.empty() || relative == L"." || *relative.begin() == L"..")
	{
		return std::nullopt;
	}
	return utility::translateWStringToString(relative.generic_wstring());
}


bool stampReference(Json& entry, const char* key, const std::filesystem::path& source, asset::EAssetType type, std::string& error)
{
	const auto metadata = asset::getOrCreateAssetMetadata(source, type, error);
	if (!metadata)
	{
		error = asset::assetPathText(source) + ": " + error;
		return false;
	}
	entry[key] = metadata->guid.toString();
	return true;
}


void rememberReferences(OutlinerLayout& layout, const scene::Scene& scene, const Json& document)
{
	const auto remember = [&](const Json& entry, const char* field, const char* slot, const std::string& path)
	{
		const auto id = entry.find(field);
		if (!path.empty() && id != entry.end() && id->is_string())
		{
			layout.asset_ids[{ slot, path }] = id->get<std::string>();
		}
	};
	remember(document, "environment_id", "environment", scene.getEnvironmentPath());
	if (document.contains("terrain_material"))
	{
		remember(document["terrain_material"], "asset_id", "terrain_material", scene.getTerrainMaterial().asset_path);
	}
	if (document.contains("terrain_cover"))
	{
		remember(document["terrain_cover"], "asset_id", "terrain_cover", scene.getTerrainCover().asset_path);
	}
	if (document.contains("foliage") && scene.getFoliage())
	{
		remember(document["foliage"], "asset_id", "foliage", scene.getFoliage()->model_path);
	}
}


bool writeEnvironment(Json& document, const std::filesystem::path& level_path, const std::string& environment_path)
{
	if (environment_path.empty())
	{
		document.erase("environment");
		document.erase("environment_id");
		return true;
	}
	const std::optional<std::string> relative_path = getDataRelativePath(level_path, environment_path);
	if (!relative_path)
	{
		return false;
	}
	document["environment"] = *relative_path;
	return true;
}

} // namespace


math::Vector3 translateRotationToEulerDegrees(const math::Matrix4x4& matrix)
{
	const float cos_y = std::hypot(matrix.at(0, 0), matrix.at(1, 0));
	const float y = std::atan2(-matrix.at(2, 0), cos_y);
	if (cos_y <= 0.000001f)
	{
		// At gimbal lock, assign the combined X/Z rotation to Z.
		return { 0.0f, math::degrees(y), math::degrees(std::atan2(-matrix.at(0, 1), matrix.at(1, 1))) };
	}

	return {
		math::degrees(std::atan2(matrix.at(2, 1), matrix.at(2, 2))),
		math::degrees(y),
		math::degrees(std::atan2(matrix.at(1, 0), matrix.at(0, 0)))
	};
}

bool createLevelFile(const std::filesystem::path& path, const std::string& name)
{
	std::error_code error;
	const bool created_folder = std::filesystem::create_directories(path.parent_path(), error);
	if (error) return false;
	if (std::filesystem::exists(path, error) || error)
	{
		return false;
	}

	Json document = Json::object();
	scene::stampSceneVersion(document);
	document["name"] = name;
	document["models"] = Json::array();
	document["camera"] = nullptr;
	document["directional_light"] = nullptr;
	if (path.extension() == ".bscene")
	{
		const auto guid = asset::Guid::generate();
		const auto bytes = Json::to_cbor(Json{ { "settings", document }, { "library", Json::object() } });
		if (guid && asset::writeSceneAsset(path, { *guid }, bytes, asset::ECompressionPolicy::kMaximum)) return true;
	}
	else if (replaceJson(path, document))
	{
		return true;
	}
	if (created_folder) std::filesystem::remove(path.parent_path(), error);
	return false;
}


OutlinerLayout loadOutlinerLayout(const std::filesystem::path& path, const scene::Scene& scene)
{
	OutlinerLayout layout;
	asset::AssetId id;
	const auto binary = path.extension() == ".bscene" ? readBinary(path, id) : Json(nullptr);
	if (path.extension() == ".bscene" && !binary.is_object()) return layout;
	const Json document = binary.is_object() ? binary["settings"] : readJson(path);
	if (!scene::getSceneFormatError(document).empty())
	{
		return layout;
	}
	rememberReferences(layout, scene, document);
	for (const auto& group : document.value("transform_groups", Json::array()))
	{
		if (!group.is_object() || !group.contains("editor_model") || group["editor_model"] != true) continue;
		const auto id = asset::Guid::parse(group.value("object_id", ""));
		if (!id || !scene.findGroup(*id)) continue;
		layout.model_roots.insert(*id);
		if (group.contains("editor_family") && group["editor_family"].is_string())
			layout.model_families[*id] = asset::Guid::parse(group["editor_family"].get<std::string>()).value_or(*id);
	}
	const Json folders = document.value("outliner_folders", Json::array());
	if (folders.is_array())
	{
		for (const Json& folder : folders)
		{
			if (!folder.is_object() || !folder.contains("label") || !folder["label"].is_string())
			{
				layout.folders.clear();
				break;
			}
			const Json parent = folder.value("parent_folder", Json(0u));
			if (!parent.is_number_unsigned() || parent.get<size_t>() > layout.folders.size())
			{
				layout.folders.clear();
				break;
			}
			layout.folders.push_back({ folder["label"].get<std::string>(), parent.get<size_t>() });
		}
	}

	const Json models = document.value("models", Json::array());
	if (models.is_array())
	{
		for (const std::shared_ptr<scene::StaticMeshActor>& actor : scene.getStaticMeshActors())
		{
			const size_t index = actor->getSourceModelIndex();
			if (index < models.size() && models[index].is_object())
			{
				layout.model_entries.emplace(actor, models[index].dump());
				const Json folder = models[index].value("editor_model_folder", Json(0u));
				if (folder.is_number_unsigned() && folder.get<size_t>() > 0 && folder.get<size_t>() <= layout.folders.size())
				{
					layout.actor_folders.emplace(actor, folder.get<size_t>());
				}
			}
		}
	}
	return layout;
}


static bool writeObjects(Json& document, const std::filesystem::path& path, const scene::Scene& scene,
	const OutlinerLayout& outliner, bool binary, std::string& error_message)
{
	const auto root = levelDataRoot(path);
	Json models = Json::array();
	for (const std::shared_ptr<scene::StaticMeshActor>& actor : scene.getStaticMeshActors())
	{
		const scene::StaticMeshActor& instance = *actor;
		const auto original = outliner.model_entries.find(actor);
		Json entry = original == outliner.model_entries.end() ? Json::object() : Json::parse(original->second, nullptr, false);
		if (!entry.is_object())
		{
			return false;
		}
		if (entry.empty())
		{
			const std::string& asset_path = instance.getMesh().resource_path;
			if (asset_path.empty())
			{
				return false;
			}
			const std::filesystem::path model_path(utility::translateStringToWString(asset_path));
			std::error_code error;
			const std::filesystem::path project = std::filesystem::current_path(error);
			const std::filesystem::path relative = model_path.lexically_relative(project);
			const bool within_project = !error && !relative.empty() && *relative.begin() != L"..";
			const std::filesystem::path stored_path = within_project ? relative : model_path;
			entry["path"] = utility::translateWStringToString(stored_path.generic_wstring());
			entry["node_transforms"] = "gltf";
		}
		const auto& source = instance.getMesh().resource_path;
		const auto& mesh = instance.getMesh();
		const auto& mesh_slots = instance.getMeshRenderer().getMeshSlots();
		if (binary && mesh.mesh_product.sub_id && !mesh_slots.empty() && mesh_slots.front().role == scene::EMeshRole::kMeshDecal)
			entry["render_role"] = "mesh_decal";
		else
			entry.erase("render_role");
		if (binary && mesh.mesh_product.sub_id)
		{
			entry["asset_id"] = mesh.mesh_product.guid.toString();
			entry["mesh_id"] = mesh.mesh_product.sub_id;
			entry["material_id"] = mesh.material_product;
			entry.erase("node_transforms");
		}
		else if (binary && !writeGeometryReference(entry, asset::assetPath(source))) return false;
		if (!entry.contains("asset_id") && !source.empty())
		{
			const auto relative = getDataRelativePath(path, source);
			if (relative && !stampReference(entry, "asset_id", root / asset::assetPath(*relative), asset::EAssetType::kModel, error_message))
			{
				return false;
			}
		}
		entry.erase("import_camera");
		entry.erase("import_directional_light");
		const math::Transform& transform = instance.getTransform();
		entry["actor_name"] = instance.getName();
		entry["object_id"] = instance.getObjectId().toString();
		if (instance.getParentId().isValid()) entry["parent_id"] = instance.getParentId().toString();
		else entry.erase("parent_id");
		entry["component_id"] = instance.getMeshRenderer().getComponentId().toString();
		entry["mobility"] = instance.getMobility() == scene::EMobility::kMovable ? "movable" : "static";
		entry.erase("movable_nodes");
		for (uint32_t node : instance.getMovableNodes())
		{
			entry["movable_nodes"].push_back({ { "index", node } });
		}
		entry["position"] = writeVector(transform.position);
		entry["rotation_euler_degrees"] = writeVector(translateRotationToEulerDegrees(transform.rotation.toMatrix4x4()));
		entry["scale"] = writeVector(transform.scale);
		if (instance.usesModelNodeTransforms())
		{
			entry.erase("node_positions");
			entry.erase("node_transform_overrides");
			for (const auto& [node_index, node_transform] : instance.getModelNodeTransformOverrides())
			{
				entry["node_transform_overrides"].push_back({
					{ "index", node_index },
					{ "local_position", writeVector(node_transform.position) },
					{ "rotation_offset_degrees", writeVector(node_transform.rotation_offset_degrees) },
					{ "scale_multiplier", writeVector(node_transform.scale_multiplier) }
				});
			}
		}
		const auto folder = outliner.actor_folders.find(actor);
		if (folder != outliner.actor_folders.end())
		{
			entry["editor_model_folder"] = folder->second;
		}
		else
		{
			entry.erase("editor_model_folder");
		}
		models.push_back(std::move(entry));
	}

	document["models"] = std::move(models);
	document.erase("transform_groups");
	for (const auto& group : scene.getGroups())
	{
		const auto& rotation = group.world.rotation;
		Json entry{
			{ "object_id", group.id.toString() },
			{ "name", group.name },
			{ "position", writeVector(group.world.position) },
			{ "rotation_xyzw", { rotation.x, rotation.y, rotation.z, rotation.w } },
			{ "scale", group.world.scale.x }
		};
		if (outliner.model_roots.contains(group.id)) entry["editor_model"] = true;
		if (const auto it = outliner.model_families.find(group.id); it != outliner.model_families.end())
			entry["editor_family"] = it->second.toString();
		if (group.parent_id.isValid()) entry["parent_id"] = group.parent_id.toString();
		document["transform_groups"].push_back(std::move(entry));
	}
	Json point_lights = Json::array();
	const auto write_point = [&](const scene::PointLight& light, bool attached)
	{
		point_lights.push_back({
			{ attached ? "owner_id" : "object_id", light.identity.object_id.toString() },
			{ "component_id", light.identity.component_id.toString() },
			{ "enabled", light.enabled },
			{ "casts_shadows", light.casts_shadows },
			{ "position", writeVector(light.position) },
			{ "color", writeVector(light.color) },
			{ "intensity", light.intensity },
			{ "radius", light.radius },
			{ "source_radius", light.source_radius }
		});
		if (light.parent_id.isValid()) point_lights.back()["parent_id"] = light.parent_id.toString();
	};
	Json area_lights = Json::array();
	const auto write_area = [&](const scene::AreaLight& light, bool attached)
	{
		area_lights.push_back({
			{ attached ? "owner_id" : "object_id", light.identity.object_id.toString() },
			{ "component_id", light.identity.component_id.toString() },
			{ "enabled", light.enabled },
			{ "position", writeVector(light.position) },
			{ "rotation_degrees", writeVector(light.rotation_degrees) },
			{ "color", writeVector(light.color) },
			{ "width", light.width },
			{ "height", light.height },
			{ "intensity", light.intensity }
		});
		if (light.parent_id.isValid()) area_lights.back()["parent_id"] = light.parent_id.toString();
	};
	for (const auto& light : scene.getStandalonePointLights()) write_point(light, false);
	for (const auto& light : scene.getStandaloneAreaLights()) write_area(light, false);
	for (const auto& actor : scene.getStaticMeshActors())
	{
		if (const auto* point = actor->getComponent<scene::PointLightComponent>()) write_point(point->getLocalLight(), true);
		if (const auto* area = actor->getComponent<scene::AreaLightComponent>()) write_area(area->getLocalLight(), true);
	}
	document["point_lights"] = std::move(point_lights);
	document["area_lights"] = std::move(area_lights);
	return true;
}


// Collect parent first even if a user reparented a previously created group.
static std::vector<scene::TransformGroup> collectBranch(const scene::Scene& level, asset::Guid id)
{
	const auto* root = level.findGroup(id);
	if (!root) return {};
	std::vector<scene::TransformGroup> result{ *root };
	result.front().parent_id = {};
	for (size_t i = 0; i < result.size(); ++i)
	{
		for (const auto& child : level.getGroups())
		{
			if (child.parent_id == result[i].id) result.push_back(child);
		}
	}
	return result;
}


std::shared_ptr<ModelPlacement> captureModel(const scene::Scene& scene, asset::Guid root, bool duplicate)
{
	const auto* source = scene.findGroup(root);
	if (!source) return {};
	auto result = std::make_shared<ModelPlacement>();
	result->groups = collectBranch(scene, root);
	result->groups.front().parent_id = source->parent_id;
	std::map<asset::Guid, asset::Guid> remap;
	for (auto& group : result->groups)
	{
		const auto original = group.id;
		if (duplicate)
		{
			group.id = asset::Guid::generate().value();
			if (original != root) group.parent_id = remap.at(group.parent_id);
		}
		remap[original] = group.id;
	}
	scene::Scene copy("Duplicate");
	if (duplicate)
	{
		for (auto group : result->groups)
		{
			if (group.id == result->groups.front().id) group.parent_id = {};
			if (!copy.addGroup(group)) return {};
		}
	}
	for (const auto& actor : scene.getStaticMeshActors())
	{
		const auto parent = remap.find(actor->getParentId());
		if (parent == remap.end()) continue;
		auto mesh = duplicate ? actor->duplicate() : actor;
		if (!mesh) return {};
		if (duplicate)
		{
			copy.addActor(mesh);
			if (!copy.setParent(mesh->getObjectId(), parent->second)) return {};
		}
		result->meshes.push_back(mesh);
	}
	const auto collect = [&](const auto& lights, auto& destination)
	{
		for (auto light : lights)
		{
			if (!remap.contains(light.parent_id)) continue;
			if (duplicate) light.identity = {};
			light.parent_id = remap.at(light.parent_id);
			destination.push_back(light);
		}
	};
	collect(scene.getStandalonePointLights(), result->points);
	collect(scene.getStandaloneAreaLights(), result->areas);
	return result;
}


bool saveModel(const std::filesystem::path& root, const std::filesystem::path& relative, const scene::Scene& level,
	asset::Guid group, std::string& error)
{
	error = "Choose an unused .bmodel name in an existing project folder.";
	if (relative.extension() != ".bmodel" || !validNewAssetPath(root, relative)) return false;
	scene::Scene branch("Model");
	error = "Invalid hierarchy or unsupported component.";
	for (const auto& node : collectBranch(level, group))
	{
		if (!branch.addGroup(node)) return false;
	}
	for (const auto& mesh : level.getStaticMeshActors())
	{
		if (!branch.findGroup(mesh->getParentId())) continue;
		auto copy = mesh->clone();
		if (!copy) return false;
		branch.addActor(copy);
	}
	for (const auto& light : level.getStandalonePointLights())
	{
		if (branch.findGroup(light.parent_id) && !branch.insertLight(light)) return false;
	}
	for (const auto& light : level.getStandaloneAreaLights())
	{
		if (branch.findGroup(light.parent_id) && !branch.insertLight(light)) return false;
	}
	if (!branch.setGroupTransform(group, {})) return false;

	Json settings = Json::object();
	error = "Select a group containing individual .bmesh placements.";
	if (branch.getStaticMeshActors().empty() || !writeObjects(settings, root / relative, branch, {}, true, error)) return false;
	for (auto& entry : settings["models"])
	{
		if (!entry.contains("mesh_id")) return false;
		entry.erase("path");
		entry.erase("name");
	}
	const auto bytes = Json::to_cbor(Json{ { "settings", settings }, { "library", Json::object() } });
	const auto guid = asset::Guid::generate();
	asset::AssetRegistry registry;
	error = "Cannot resolve model dependencies or component IDs.";
	if (!guid || !registry.scan(root, asset::EScanMode::kReadOnly, false) ||
		!scene::resolveSceneProducts(registry, { { *guid }, bytes })) return false;

	// Publish without replacement even when another editor creates the same file during validation.
	const auto path = root / relative;
	const auto staging = path.parent_path() / (guid->toString() + ".bmodel");
	error = "Could not publish model. Check the destination name and permissions.";
	if (!asset::writeModelAsset(staging, { *guid }, bytes)) return false;
	if (!MoveFileW(staging.c_str(), path.c_str()))
	{
		std::error_code ignored;
		std::filesystem::remove(staging, ignored);
		return false;
	}
	error.clear();
	return true;
}


bool ModelPlacement::apply(scene::Scene& level) const
{
	size_t count = points.size();
	for (const auto& mesh : meshes)
	{
		if (mesh->getComponent<scene::PointLightComponent>()) ++count;
		if (level.findActor(mesh->getObjectId()) || level.findGroup(mesh->getObjectId())) return false;
	}
	if (level.getPointLights().size() + count > scene::kMaxPointLights) return false;
	for (const auto& node : groups) if (level.findGroup(node.id) || level.findActor(node.id)) return false;
	for (const auto& light : points) if (level.findActor(light.identity.object_id)) return false;
	for (const auto& light : areas) if (level.findActor(light.identity.object_id)) return false;
	for (const auto& node : groups)
	{
		if (!level.addGroup(node))
		{
			undo(level);
			return false;
		}
	}
	for (const auto& mesh : meshes) level.addActor(mesh);
	const auto insert = [&](const auto& light) { return level.insertLight(light); };
	if (!std::ranges::all_of(points, insert) || !std::ranges::all_of(areas, insert))
	{
		undo(level);
		return false;
	}
	return true;
}


void ModelPlacement::undo(scene::Scene& level) const
{
	for (const auto& light : points) level.removeLight(light.identity);
	for (const auto& light : areas) level.removeLight(light.identity);
	for (const auto& mesh : meshes) level.removeActor(mesh);
	for (auto it = groups.rbegin(); it != groups.rend(); ++it) level.removeEmptyGroup(it->id);
}


std::shared_ptr<ModelPlacement> placeModel(const asset::AssetRegistry& registry, asset::Guid id, scene::Scene& level,
	const math::Transform& world, std::string& error)
{
	error = "Invalid model, missing dependencies or unsupported transform.";
	auto branch = scene::loadModelBranch(registry, id, level.getResourceManager());
	if (!branch) return {};
	const auto root = std::ranges::find_if(branch->getGroups(), [](const auto& group) { return !group.parent_id.isValid(); });
	if (root == branch->getGroups().end() || !branch->setGroupTransform(root->id, world)) return {};
	auto placement = std::make_shared<ModelPlacement>();
	placement->groups = collectBranch(*branch, root->id);
	placement->meshes = branch->getStaticMeshActors();
	placement->points = branch->getStandalonePointLights();
	placement->areas = branch->getStandaloneAreaLights();
	if (!placement->apply(level))
	{
		error = "Could not place model. Check the point light limit and object IDs.";
		return {};
	}
	error.clear();
	return placement;
}


bool prepareTerrainMaterial(const asset::AssetRegistry& registry, asset::AssetId id, scene::Scene& level, scene::TerrainMaterial& material)
{
	asset::LoadedModelData model;
	if (!asset::loadMaterialAsset(registry, id, model) || model.materials.empty() || !scene::isTerrainMaterialSupported(model.materials.front()))
	{
		return false;
	}

	material.asset_path = asset::assetPathText(registry.root() / asset::assetPath(scene::terrainMaterialProductPath(id)));
	const std::string key = scene::ResourceManager::terrainMaterialResourceKey(material.asset_path);
	level.getResourceManager().registerCookedModel(key, id, std::move(model));
	return true;
}


bool saveLevel(const std::filesystem::path& path, const scene::Scene& scene, OutlinerLayout& outliner, std::string& error_message)
{
	// The file may have been replaced by a newer editor since the level was opened.
	const bool binary = path.extension() == ".bscene";
	asset::AssetId scene_id;
	const auto original_data = binary ? readBinary(path, scene_id) : Json(nullptr);
	if (binary && !original_data.is_object())
	{
		error_message = "Cannot read the original binary scene.";
		return false;
	}
	Json document = binary ? original_data["settings"] : readJson(path);
	error_message = scene::getSceneFormatError(document);
	if (!error_message.empty() || !writeEnvironment(document, path, scene.getEnvironmentPath()))
	{
		return false;
	}
	scene::stampSceneVersion(document);

	const auto root = levelDataRoot(path);
	if (document.contains("environment"))
	{
		const auto id = outliner.asset_ids.find({ "environment", scene.getEnvironmentPath() });
		if (id != outliner.asset_ids.end())
		{
			document["environment_id"] = id->second;
		}
		else if (binary)
		{
			const auto sky = asset::inspectEnvironmentAsset(asset::assetPath(scene.getEnvironmentPath()));
			if (!sky) return false;
			document["environment_id"] = sky->guid.toString();
		}
		else if (!stampReference(document, "environment_id", asset::assetPath(scene.getEnvironmentPath()),
			asset::EAssetType::kTexture, error_message))
		{
			return false;
		}
	}
	if (!writeObjects(document, path, scene, outliner, binary, error_message)) return false;
	if (const scene::Terrain* terrain = scene.getTerrain())
	{
		Json samples = Json::array();
		Json exposure = Json::array();
		const std::span<const float> heights = terrain->getHeights();
		const std::span<const uint8_t> mask = terrain->getExposure();
		for (size_t index = 0; index < heights.size(); ++index)
		{
			const float height = heights[index];
			if (!std::isfinite(height))
			{
				return false;
			}
			if (height != 0.0f)
			{
				samples.push_back(Json::array({ index, height }));
			}
			if (mask[index] != 0)
			{
				exposure.push_back(Json::array({ index, mask[index] }));
			}
		}

		const uint32_t version = !exposure.empty() ? scene::Terrain::kCoverageFileVersion :
			(samples.empty() ? scene::Terrain::kFlatFileVersion : scene::Terrain::kFileVersion);
		Json terrain_document = {
			{ "version", version },
			{ "chunks_per_axis", terrain->getChunksPerAxis() },
			{ "cells_per_chunk", scene::Terrain::kCellsPerChunk },
			{ "cell_size", scene::Terrain::kCellSize }
		};
		if (version != scene::Terrain::kFlatFileVersion)
		{
			terrain_document["samples"] = std::move(samples);
		}
		if (!exposure.empty())
		{
			terrain_document["exposure"] = std::move(exposure);
		}
		document["terrain"] = std::move(terrain_document);
	}
	else
	{
		document.erase("terrain");
	}
	const scene::TerrainMaterial& terrain_material = scene.getTerrainMaterial();
	if (scene.getTerrain() && !terrain_material.asset_path.empty())
	{
		const std::optional<std::string> relative_path = getDataRelativePath(path, terrain_material.asset_path);
		if (!relative_path)
		{
			return false;
		}
		document["terrain_material"] = { { "asset", *relative_path }, { "tile_size_meters", terrain_material.tile_size_meters } };
	}
	else
	{
		document.erase("terrain_material");
	}
	const scene::TerrainMaterial& terrain_cover = scene.getTerrainCover();
	if (scene.getTerrain() && !terrain_cover.asset_path.empty())
	{
		const std::optional<std::string> relative_path = getDataRelativePath(path, terrain_cover.asset_path);
		if (!relative_path)
		{
			return false;
		}
		document["terrain_cover"] = { { "asset", *relative_path }, { "tile_size_meters", terrain_cover.tile_size_meters } };
	}
	else
	{
		document.erase("terrain_cover");
	}
	if (const std::shared_ptr<const scene::FoliageLayer>& foliage = scene.getFoliage())
	{
		const std::filesystem::path asset(utility::translateStringToWString(foliage->model_path));
		const std::filesystem::path relative = asset.lexically_normal();
		if (relative.empty() || relative.has_root_path() || relative == L"." || *relative.begin() == L".." ||
			foliage->instances.size() > scene::kMaxFoliageInstances)
		{
			return false;
		}
		Json instances = Json::array();
		for (const scene::FoliageInstance& instance : foliage->instances)
		{
			if (!std::isfinite(instance.position.x) || !std::isfinite(instance.position.y) ||
				!std::isfinite(instance.scale) || instance.scale <= 0.0f || !std::isfinite(instance.yaw_radians))
			{
				return false;
			}
			instances.push_back({ instance.position.x, instance.position.y, instance.scale, instance.yaw_radians });
		}
		document["foliage"] = {
			{ "asset", utility::translateWStringToString(relative.generic_wstring()) },
			{ "instances", std::move(instances) }
		};
	}
	else
	{
		document.erase("foliage");
	}
	document.erase("outliner_folders");
	for (const OutlinerFolder& folder : outliner.folders)
	{
		document["outliner_folders"].push_back({ { "label", folder.label }, { "parent_folder", folder.parent } });
	}
	document["exposure_ev"] = scene.getExposureEv();
	document["diffuse_ibl_intensity"] = scene.getDiffuseIblIntensity();
	document["point_shadow_map_budget"] = scene.getPointShadowMapBudget();
	document["sky_sun"] = scene.showsSunDisk() ? "follow_light" : "off";
	Json& stored_camera = document["camera"];
	if (scene.hasCamera())
	{
		const scene::Camera& camera = scene.getCamera();
		if (!stored_camera.is_object())
		{
			stored_camera = Json::object();
		}
		const bool fps_camera = camera.getType() == scene::ECameraType::kFps;
		stored_camera["type"] = fps_camera ? "fps" : "base";
		stored_camera["eye"] = writeVector(camera.getPosition());
		stored_camera["target"] = writeVector(camera.getTarget());
		stored_camera["up"] = writeVector(camera.getUp());
		stored_camera["fov_degrees"] = math::degrees(camera.getFovY());
		stored_camera["aspect"] = camera.getAspect();
		stored_camera["near"] = camera.getNearPlane();
		stored_camera["far"] = camera.getFarPlane();
		if (fps_camera)
		{
			stored_camera["move_speed"] = static_cast<const scene::FpsCamera&>(camera).getMoveSpeed();
		}
	}
	else
	{
		stored_camera = nullptr;
	}

	Json& directional = document["directional_light"];
	if (scene.hasDirectionalLight())
	{
		const scene::DirectionalLight& sun = scene.getDirectionalLight();
		if (!directional.is_object())
		{
			directional = Json::object();
		}
		directional["enabled"] = sun.enabled;
		directional["direction_to_light"] = writeVector(sun.direction_to_light);
		directional["color"] = writeVector(sun.color);
		directional.erase(sun.use_lux ? "intensity" : "intensity_lux");
		directional[sun.use_lux ? "intensity_lux" : "intensity"] = sun.intensity;
		switch (sun.shadow_filter)
		{
		case scene::EShadowFilter::kPcf:
			directional["shadow_filter"] = "pcf";
			break;
		case scene::EShadowFilter::kPcss:
			directional["shadow_filter"] = "pcss";
			break;
		case scene::EShadowFilter::kUnfiltered:
			directional["shadow_filter"] = "unfiltered";
			break;
		}
		directional["shadow_light_angular_radius_degrees"] = sun.shadow_light_angular_radius_degrees;
	}
	else
	{
		directional = nullptr;
	}

	Json& stored_fog = document["fog"];
	if (scene.hasFog())
	{
		const scene::FogSettings& fog = scene.getFog();
		if (!stored_fog.is_object())
		{
			stored_fog = Json::object();
		}
		stored_fog["enabled"] = fog.enabled;
		stored_fog["density"] = fog.density;
		stored_fog["base_height"] = fog.base_height;
		stored_fog["height_falloff"] = fog.height_falloff;
		stored_fog["color"] = writeVector(fog.color);
	}
	else
	{
		stored_fog = nullptr;
	}

	const auto stamp_layer = [&](const char* key, const std::string& source)
	{
		if (!document.contains(key))
		{
			return true;
		}
		auto& layer = document[key];
		if (binary)
		{
			const std::filesystem::path file = asset::assetPath(source);
			if (std::string_view(key) == "foliage") return writeGeometryReference(layer, file);
			const asset::AssetId material = scene::terrainMaterialProductId(file);
			if (!material.isValid()) return false;
			layer["asset_id"] = material.guid.toString();
			layer["material_id"] = material.sub_id;
			return true;
		}
		const auto id = outliner.asset_ids.find({ key, source });
		if (id != outliner.asset_ids.end())
		{
			layer["asset_id"] = id->second;
			return true;
		}
		const auto file = root / asset::assetPath(layer["asset"].get<std::string>());
		std::error_code ec;
		// Missing foliage is intentionally retained so the artist can restore the source later.
		return !std::filesystem::is_regular_file(file, ec) || stampReference(layer, "asset_id", file, asset::EAssetType::kModel, error_message);
	};
	if (!stamp_layer("terrain_material", terrain_material.asset_path) || !stamp_layer("terrain_cover", terrain_cover.asset_path) ||
		(scene.getFoliage() && !stamp_layer("foliage", scene.getFoliage()->model_path)))
	{
		return false;
	}
	error_message = scene::getIdentityError(document);
	if (!error_message.empty()) return false;
	if (binary)
	{
		if (!saveBinary(path, scene_id, document, original_data, error_message))
		{
			if (error_message.empty()) error_message = "Could not save binary scene or resolve its model assets.";
			return false;
		}
	}
	else
	{
		if (!asset::getOrCreateAssetMetadata(path, asset::EAssetType::kScene, error_message))
		{
			return false;
		}
		// Refuse ambiguous references before committing an otherwise valid scene to disk.
		if (asset::hasSceneReferences(document))
		{
			if (!asset::resolveSceneReferences(document, root, error_message))
			{
				return false;
			}
			std::error_code ec;
			const auto project = std::filesystem::current_path(ec);
			for (Json& entry : document["models"])
			{
				if (!ec && entry.contains("asset_id"))
				{
					const auto relative = asset::assetPath(entry["path"].get<std::string>()).lexically_relative(project);
					if (!relative.empty() && *relative.begin() != L"..")
					{
						entry["path"] = asset::assetPathText(relative);
					}
				}
			}
		}
		if (!replaceJson(path, document))
		{
			return false;
		}
	}

	rememberReferences(outliner, scene, document);
	size_t index = 0;
	for (const std::shared_ptr<scene::StaticMeshActor>& actor : scene.getStaticMeshActors())
	{
		outliner.model_entries[actor] = document["models"][index].dump(-1, ' ', false, Json::error_handler_t::replace);
		actor->setSourceModelIndex(index++);
	}
	return true;
}


bool setStartupLevel(const std::filesystem::path& path, const std::string& name)
{
	Json document = readJson(path);
	if (!document.is_object())
	{
		return false;
	}
	Json& options = document["engine"];
	if (!options.is_array())
	{
		return false;
	}
	for (Json& option : options)
	{
		if (option.is_object() && option.contains("default_scene_name"))
		{
			option["default_scene_name"] = name;
			return replaceJson(path, document);
		}
	}
	options.push_back({ { "default_scene_name", name } });
	return replaceJson(path, document);
}

} // namespace editor
