#include "levelstorage.h"

#include <engine/core/utility/utility.h>
#include <engine/math/math_utils.h>
#include <engine/scene/scene.h>
#include <engine/scene/camera.h>

#define JSON_NOEXCEPTION
#include <json.hpp>

#include <cmath>
#include <fstream>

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

OutlinerLayout loadOutlinerLayout(const std::filesystem::path& path, const scene::Scene& scene)
{
	OutlinerLayout layout;
	const Json document = readJson(path);
	if (!document.is_object())
	{
		return layout;
	}
	const Json folders = document.value("outliner_folders", Json::array());
	if (folders.is_array())
	{
		for (const Json& folder : folders)
		{
			if (!folder.is_object() || !folder.contains("label") || !folder["label"].is_string())
			{
				return {};
			}
			const Json parent = folder.value("parent_folder", Json(0u));
			if (!parent.is_number_unsigned() || parent.get<size_t>() > layout.folders.size())
			{
				return {};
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


bool saveLevel(const std::filesystem::path& path, const scene::Scene& scene, const OutlinerLayout& outliner)
{
	Json document = readJson(path);
	if (!document.is_object())
	{
		return false;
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
		entry.erase("import_camera");
		entry.erase("import_directional_light");
		const math::Transform& transform = instance.getTransform();
		entry["actor_name"] = instance.getName();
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
	document.erase("outliner_folders");
	for (const OutlinerFolder& folder : outliner.folders)
	{
		document["outliner_folders"].push_back({ { "label", folder.label }, { "parent_folder", folder.parent } });
	}
	document["exposure_ev"] = scene.getExposureEv();
	document["diffuse_ibl_intensity"] = scene.getDiffuseIblIntensity();
	if (scene.usesDirectionalSkySun())
	{
		document["sky_sun"] = "follow_light";
	}
	else if (document.contains("sky_sun") && document["sky_sun"] == "follow_light")
	{
		document.erase("sky_sun");
	}
	const scene::Camera& camera = scene.getCamera();
	Json& stored_camera = document["camera"];
	if (!stored_camera.is_object())
	{
		stored_camera = Json::object();
	}
	stored_camera["type"] = camera.getType() == scene::ECameraType::kFps ? "fps" : "base";
	stored_camera["eye"] = writeVector(camera.getPosition());
	stored_camera["target"] = writeVector(camera.getTarget());
	stored_camera["up"] = writeVector(camera.getUp());
	stored_camera["fov_degrees"] = math::degrees(camera.getFovY());
	stored_camera["aspect"] = camera.getAspect();
	stored_camera["near"] = camera.getNearPlane();
	stored_camera["far"] = camera.getFarPlane();

	const scene::DirectionalLight& sun = scene.getDirectionalLight();
	Json& directional = document["directional_light"];
	if (!directional.is_object())
	{
		directional = Json::object();
	}
	directional["enabled"] = sun.enabled;
	directional["direction_to_light"] = writeVector(sun.direction_to_light);
	directional["color"] = writeVector(sun.color);
	directional.erase(sun.use_lux ? "intensity" : "intensity_lux");
	directional[sun.use_lux ? "intensity_lux" : "intensity"] = sun.intensity;
	Json point_lights = Json::array();
	for (const scene::PointLight& light : scene.getPointLights())
	{
		point_lights.push_back({
			{ "enabled", light.enabled },
			{ "position", writeVector(light.position) },
			{ "color", writeVector(light.color) },
			{ "intensity", light.intensity },
			{ "radius", light.radius }
		});
	}
	document["point_lights"] = std::move(point_lights);
	if (!replaceJson(path, document))
	{
		return false;
	}

	size_t index = 0;
	for (const std::shared_ptr<scene::StaticMeshActor>& actor : scene.getStaticMeshActors())
	{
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
