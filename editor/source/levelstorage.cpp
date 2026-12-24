#include "levelstorage.h"

#include <engine/asset/scenereferences.h>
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
	// Level files live at <data root>/scenes/<level>/<level>.json.
	std::error_code error;
	const std::filesystem::path data_root = std::filesystem::weakly_canonical(level_path.parent_path().parent_path().parent_path(), error);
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
	if (!std::filesystem::create_directories(path.parent_path(), error))
	{
		return false;
	}

	Json document = Json::object();
	scene::stampSceneVersion(document);
	document["name"] = name;
	document["models"] = Json::array();
	document["camera"] = nullptr;
	document["directional_light"] = nullptr;
	if (replaceJson(path, document))
	{
		return true;
	}
	std::filesystem::remove(path.parent_path(), error);
	return false;
}


OutlinerLayout loadOutlinerLayout(const std::filesystem::path& path, const scene::Scene& scene)
{
	OutlinerLayout layout;
	const Json document = readJson(path);
	if (!scene::getSceneFormatError(document).empty())
	{
		return layout;
	}
	rememberReferences(layout, scene, document);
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


bool saveLevel(const std::filesystem::path& path, const scene::Scene& scene, OutlinerLayout& outliner, std::string& error_message)
{
	// The file may have been replaced by a newer editor since the level was opened.
	Json document = readJson(path);
	error_message = scene::getSceneFormatError(document);
	if (!error_message.empty() || !writeEnvironment(document, path, scene.getEnvironmentPath()))
	{
		return false;
	}
	scene::stampSceneVersion(document);

	const auto root = path.parent_path().parent_path().parent_path();
	if (document.contains("environment"))
	{
		const auto id = outliner.asset_ids.find({ "environment", scene.getEnvironmentPath() });
		if (id != outliner.asset_ids.end())
		{
			document["environment_id"] = id->second;
		}
		else if (!stampReference(document, "environment_id", asset::assetPath(scene.getEnvironmentPath()),
			asset::EAssetType::kTexture, error_message))
		{
			return false;
		}
	}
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

	Json point_lights = Json::array();
	for (const scene::PointLight& light : scene.getPointLights())
	{
		point_lights.push_back({
			{ "enabled", light.enabled },
			{ "casts_shadows", light.casts_shadows },
			{ "position", writeVector(light.position) },
			{ "color", writeVector(light.color) },
			{ "intensity", light.intensity },
			{ "radius", light.radius },
			{ "source_radius", light.source_radius }
		});
	}
	document["point_lights"] = std::move(point_lights);
	Json area_lights = Json::array();
	for (const scene::AreaLight& light : scene.getAreaLights())
	{
		area_lights.push_back({
			{ "enabled", light.enabled },
			{ "position", writeVector(light.position) },
			{ "rotation_degrees", writeVector(light.rotation_degrees) },
			{ "color", writeVector(light.color) },
			{ "width", light.width },
			{ "height", light.height },
			{ "intensity", light.intensity }
		});
	}
	document["area_lights"] = std::move(area_lights);
	const auto stamp_layer = [&](const char* key, const std::string& source)
	{
		if (!document.contains(key))
		{
			return true;
		}
		auto& layer = document[key];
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
