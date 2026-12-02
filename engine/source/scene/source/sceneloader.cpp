#include "engine/scene/sceneloader.h"
#include "engine/scene/resourcemanager.h"
#include "engine/scene/common.h"
#include "engine/scene/scene.h"
#include "engine/scene/camera.h"
#include "engine/scene/fpscamera.h"

#include "actor.hpp"
#include "../../../third_party/tinygltf/source/json.hpp"

#include <engine/math/math_utils.h>
#include <engine/core/asset/modelloader.h>
#include <engine/core/utility/log.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>


namespace scene {

struct SceneModelEntry
{
	std::string model_name;
	std::string model_path;
	std::string actor_name;
	std::map<uint32_t, ModelNodeTransformOverride> node_transforms;
	size_t source_index = StaticMeshActor::kNoSourceModelIndex;
	bool use_gltf_node_transforms = false;
	math::Vector3 position = math::Vector3(0.0f, 0.0f, 0.0f);
	math::Vector3 scale = math::Vector3(1.0f, 1.0f, 1.0f);
	math::Vector3 rotation_euler_degrees = math::Vector3(0.0f, 0.0f, 0.0f);
	math::Vector3 translation_amplitude = {};
	float translation_period_seconds = 4.0f;
};


class OscillatingMeshActor final : public StaticMeshActor
{
public:
	OscillatingMeshActor(const math::Vector3& base_position, const math::Vector3& amplitude, double period_seconds)
		: StaticMeshActor("oscillating_mesh")
		, base_position_(base_position)
		, amplitude_(amplitude)
		, period_seconds_(period_seconds)
	{
	}

	std::shared_ptr<Actor> clone() const override
	{
		std::shared_ptr<OscillatingMeshActor> actor =
			std::make_shared<OscillatingMeshActor>(transform_.position, amplitude_, period_seconds_);
		return copyMeshStateTo(*actor) ? actor : nullptr;
	}

	void update(double dt) override
	{
		elapsed_seconds_ = std::fmod(elapsed_seconds_ + dt, period_seconds_);
		const float phase = static_cast<float>(elapsed_seconds_ / period_seconds_) * math::constants::kTwoPi;
		transform_.position = base_position_ + amplitude_ * std::sin(phase);
	}

private:
	math::Vector3 base_position_;
	math::Vector3 amplitude_;
	double period_seconds_;
	double elapsed_seconds_ = 0.0;
};


static std::string readTextFile(const std::string& path)
{
	std::ifstream file(path, std::ios::in | std::ios::binary);
	if (!file)
	{
		LOG_ERROR("Scene", "Could not open scene file '{}'.", path);
		return {};
	}

	std::ostringstream stream;
	stream << file.rdbuf();
	if (!stream || file.bad())
	{
		LOG_ERROR("Scene", "Scene file '{}' is empty or could not be read.", path);
		return {};
	}
	return stream.str();
}


static std::string resolveScenesDirectory(const std::string& data_root_path)
{
	const std::string root = data_root_path.empty() ? kDataDirectory : data_root_path;
	return root + "/" + kScenesDirectory;
}


static std::string resolveSceneFilePath(const std::string& scene_name, const std::string& data_root_path)
{
	if (scene_name.empty())
	{
		return {};
	}

	return resolveScenesDirectory(data_root_path) + "/" + scene_name + "/" + scene_name + ".json";
}


static std::string extractStringValue(std::string_view text, std::string_view key)
{
	const std::string pattern = std::string("\"") + std::string(key) + "\"";
	const size_t key_pos = text.find(pattern);
	if (key_pos == std::string_view::npos)
	{
		return {};
	}

	const size_t colon_pos = text.find(':', key_pos + pattern.size());
	if (colon_pos == std::string_view::npos)
	{
		return {};
	}

	const size_t first_quote = text.find('"', colon_pos + 1);
	if (first_quote == std::string_view::npos)
	{
		return {};
	}

	const size_t second_quote = text.find('"', first_quote + 1);
	if (second_quote == std::string_view::npos)
	{
		return {};
	}

	return std::string(text.substr(first_quote + 1, second_quote - first_quote - 1));
}


static void extractBoolValue(std::string_view text, std::string_view key, bool& value)
{
	const std::string pattern = std::string("\"") + std::string(key) + "\"";
	const size_t key_pos = text.find(pattern);
	if (key_pos == std::string_view::npos)
	{
		return;
	}
	const size_t colon_pos = text.find(':', key_pos + pattern.size());
	if (colon_pos == std::string_view::npos)
	{
		return;
	}
	const size_t value_pos = text.find_first_not_of(" \t\r\n", colon_pos + 1);
	if (value_pos != std::string_view::npos)
	{
		const std::string_view token = text.substr(value_pos);
		if (token.starts_with("true") || token.starts_with("false"))
		{
			value = token.starts_with("true");
		}
	}
}


static std::string extractObjectValue(std::string_view text, std::string_view key)
{
	const std::string pattern = std::string("\"") + std::string(key) + "\"";
	const size_t key_pos = text.find(pattern);
	if (key_pos == std::string_view::npos)
	{
		return {};
	}

	const size_t colon_pos = text.find(':', key_pos + pattern.size());
	if (colon_pos == std::string_view::npos)
	{
		return {};
	}

	size_t object_begin = text.find('{', colon_pos + 1);
	if (object_begin == std::string_view::npos)
	{
		return {};
	}

	int depth = 0;
	size_t object_end = std::string_view::npos;
	for (size_t i = object_begin; i < text.size(); ++i)
	{
		if (text[i] == '{')
		{
			++depth;
		}
		else if (text[i] == '}')
		{
			--depth;
			if (depth == 0)
			{
				object_end = i;
				break;
			}
		}
	}

	if (object_end == std::string_view::npos || object_end <= object_begin)
	{
		return {};
	}

	return std::string(text.substr(object_begin, object_end - object_begin + 1));
}


static std::vector<std::string> extractObjectsArray(std::string_view text, std::string_view key)
{
	std::vector<std::string> result;

	const std::string pattern = std::string("\"") + std::string(key) + "\"";
	const size_t key_pos = text.find(pattern);
	if (key_pos == std::string_view::npos)
	{
		return result;
	}

	const size_t colon_pos = text.find(':', key_pos + pattern.size());
	if (colon_pos == std::string_view::npos)
	{
		return result;
	}

	size_t array_begin = text.find('[', colon_pos + 1);
	if (array_begin == std::string_view::npos)
	{
		return result;
	}

	int array_depth = 0;
	size_t array_end = std::string_view::npos;
	for (size_t i = array_begin; i < text.size(); ++i)
	{
		if (text[i] == '[')
		{
			++array_depth;
		}
		else if (text[i] == ']')
		{
			--array_depth;
			if (array_depth == 0)
			{
				array_end = i;
				break;
			}
		}
	}

	if (array_end == std::string_view::npos)
	{
		return result;
	}

	int object_depth = 0;
	size_t object_begin = std::string_view::npos;
	for (size_t i = array_begin + 1; i < array_end; ++i)
	{
		if (text[i] == '{')
		{
			if (object_depth == 0)
			{
				object_begin = i;
			}
			++object_depth;
		}
		else if (text[i] == '}')
		{
			--object_depth;
			if (object_depth == 0 && object_begin != std::string_view::npos)
			{
				result.emplace_back(text.substr(object_begin, i - object_begin + 1));
				object_begin = std::string_view::npos;
			}
		}
	}

	return result;
}


static bool extractNumberValue(std::string_view text, std::string_view key, float& value)
{
	const std::string pattern = std::string("\"") + std::string(key) + "\"";
	const size_t key_pos = text.find(pattern);
	if (key_pos == std::string_view::npos)
	{
		return false;
	}

	size_t colon_pos = text.find(':', key_pos + pattern.size());
	if (colon_pos == std::string_view::npos)
	{
		return false;
	}

	size_t number_begin = colon_pos + 1;
	while (number_begin < text.size() && std::isspace(static_cast<unsigned char>(text[number_begin])) != 0)
	{
		++number_begin;
	}

	if (number_begin >= text.size())
	{
		return false;
	}

	size_t number_end = number_begin;
	while (number_end < text.size())
	{
		const char c = text[number_end];
		if ((c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.' || c == 'e' || c == 'E')
		{
			++number_end;
			continue;
		}
		break;
	}

	if (number_end <= number_begin)
	{
		return false;
	}

	try
	{
		value = std::stof(std::string(text.substr(number_begin, number_end - number_begin)));
	}
	catch (...)
	{
		return false;
	}

	return true;
}


static bool extractVector3Value(std::string_view text, std::string_view key, math::Vector3& out_value)
{
	const std::string pattern = std::string("\"") + std::string(key) + "\"";
	const size_t key_pos = text.find(pattern);
	if (key_pos == std::string_view::npos)
	{
		return false;
	}

	size_t colon_pos = text.find(':', key_pos + pattern.size());
	if (colon_pos == std::string_view::npos)
	{
		return false;
	}

	size_t array_begin = text.find('[', colon_pos + 1);
	if (array_begin == std::string_view::npos)
	{
		return false;
	}

	size_t array_end = text.find(']', array_begin + 1);
	if (array_end == std::string_view::npos)
	{
		return false;
	}

	std::string array_text = std::string(text.substr(array_begin + 1, array_end - array_begin - 1));
	std::replace(array_text.begin(), array_text.end(), ',', ' ');
	std::istringstream stream(array_text);
	float x = 0.0f;
	float y = 0.0f;
	float z = 0.0f;
	if (!(stream >> x >> y >> z))
	{
		return false;
	}

	out_value = math::Vector3(x, y, z);
	return true;
}


static std::string getDirectoryFromPath(const std::string& file_path)
{
	const size_t slash = file_path.find_last_of("/\\");
	if (slash == std::string::npos)
	{
		return {};
	}
	return file_path.substr(0, slash);
}


static std::string resolvePathRelativeToDirectory(const std::string& relative_or_absolute_path, const std::string& directory)
{
	if (relative_or_absolute_path.empty())
	{
		return relative_or_absolute_path;
	}

	if (relative_or_absolute_path.size() >= 2 && relative_or_absolute_path[1] == ':')
	{
		return relative_or_absolute_path;
	}

	if (relative_or_absolute_path[0] == '/' || relative_or_absolute_path[0] == '\\')
	{
		return relative_or_absolute_path;
	}

	if (directory.empty())
	{
		return relative_or_absolute_path;
	}

	return directory + "/" + relative_or_absolute_path;
}


static std::string resolveModelPath(const std::string& scene_path, const std::string& model_name, const std::string& data_root_path)
{
	if (model_name.empty())
	{
		return {};
	}

	const std::string root = data_root_path.empty() ? "data" : data_root_path;
	if (scene_path.empty())
	{
		return root + "/" + kScenesDirectory + "/" + kModelsDirectory + "/" + model_name;
	}

	return root + "/" + kScenesDirectory + "/" + scene_path + "/" + kModelsDirectory + "/" + model_name;
}


static std::vector<SceneModelEntry> extractModelEntries(std::string_view json_text)
{
	std::vector<SceneModelEntry> entries;
	const std::vector<std::string> model_objects = extractObjectsArray(json_text, "models");
	for (size_t index = 0; index < model_objects.size(); ++index)
	{
		const std::string& model_object = model_objects[index];
		SceneModelEntry entry;
		entry.model_name = extractStringValue(model_object, "name");
		entry.model_path = extractStringValue(model_object, "path");
		entry.actor_name = extractStringValue(model_object, "actor_name");
		entry.source_index = index;
		entry.use_gltf_node_transforms = extractStringValue(model_object, "node_transforms") == "gltf";

		std::vector<std::string> node_objects = extractObjectsArray(model_object, "node_positions");
		const std::vector<std::string> node_transforms = extractObjectsArray(model_object, "node_transform_overrides");
		node_objects.insert(node_objects.end(), node_transforms.begin(), node_transforms.end());
		for (const std::string& node_object : node_objects)
		{
			float node_index = 0.0f;
			math::Vector3 position;
			if (extractNumberValue(node_object, "index", node_index) && node_index >= 0.0f && node_index < 4294967296.0f &&
				std::floor(node_index) == node_index && extractVector3Value(node_object, "local_position", position) &&
				std::isfinite(position.x) && std::isfinite(position.y) && std::isfinite(position.z))
			{
				ModelNodeTransformOverride transform;
				transform.position = position;

				math::Vector3 rotation;
				if (extractVector3Value(node_object, "rotation_offset_degrees", rotation) &&
					std::isfinite(rotation.x) && std::isfinite(rotation.y) && std::isfinite(rotation.z))
				{
					transform.rotation_offset_degrees = rotation;
				}

				math::Vector3 scale;
				if (extractVector3Value(node_object, "scale_multiplier", scale) &&
					std::isfinite(scale.x) && std::isfinite(scale.y) && std::isfinite(scale.z) &&
					scale.x != 0.0f && scale.y != 0.0f && scale.z != 0.0f)
				{
					transform.scale_multiplier = scale;
				}
				entry.node_transforms[static_cast<uint32_t>(node_index)] = transform;
			}
		}

		extractVector3Value(model_object, "position", entry.position);
		extractVector3Value(model_object, "scale", entry.scale);
		extractVector3Value(model_object, "rotation_euler_degrees", entry.rotation_euler_degrees);
		extractVector3Value(model_object, "translation_amplitude", entry.translation_amplitude);
		float period_seconds = 0.0f;
		if (extractNumberValue(model_object, "translation_period_seconds", period_seconds)
			&& period_seconds > 0.0f && std::isfinite(period_seconds))
		{
			entry.translation_period_seconds = period_seconds;
		}

		if (!entry.model_name.empty() || !entry.model_path.empty())
		{
			entries.push_back(entry);
		}
	}

	return entries;
}


static std::shared_ptr<StaticMeshActor> addActorsFromLoadedModel(
	Scene& scene,
	const asset::LoadedModelData& loaded_model,
	const std::string& resource_path,
	const math::Transform& base_transform,
	const SceneModelEntry& entry,
	const std::string& actor_name = "gltf_actor")
{
	const math::Vector3& amplitude = entry.translation_amplitude;
	std::shared_ptr<StaticMeshActor> actor;
	if (amplitude.x != 0.0f || amplitude.y != 0.0f || amplitude.z != 0.0f)
	{
		actor = std::make_shared<OscillatingMeshActor>(base_transform.position, amplitude, entry.translation_period_seconds);
	}
	else
	{
		actor = std::make_shared<StaticMeshActor>(actor_name);
	}
	actor->getTransform() = base_transform;
	actor->setSourceModelIndex(entry.source_index);
	const bool use_node_transforms = (entry.use_gltf_node_transforms || loaded_model.use_node_transforms_by_default) &&
		!loaded_model.mesh_instances.empty();
	actor->setModelNodes(loaded_model.nodes, use_node_transforms);

	scene::MeshRendererComponent& mesh_renderer = actor->getMeshRenderer();
	mesh_renderer.clearMeshSlots();

#ifndef BOREAL_DEPLOY
	std::vector<math::AABB> primitive_bounds(loaded_model.primitives.size());
	for (size_t index = 0; index < loaded_model.primitives.size(); ++index)
	{
		for (const asset::LoadedMeshData::Vertex& vertex : loaded_model.primitives[index].mesh_data.vertices)
		{
			primitive_bounds[index].expand({ vertex.position[0], vertex.position[1], vertex.position[2] });
		}
	}
#endif

	const auto add_slot = [&](const asset::LoadedPrimitiveData& primitive_data, const math::Matrix4x4& local_transform, uint32_t node_index)
	{
		scene::MeshSlot& slot = mesh_renderer.addMeshSlot();
		slot.local_transform = local_transform;
		slot.model_node_index = node_index;
#ifndef BOREAL_DEPLOY
		slot.local_bounds = primitive_bounds[static_cast<size_t>(&primitive_data - loaded_model.primitives.data())];
#endif
		slot.mesh.resource_path = resource_path;
		slot.mesh.primitive = EMeshPrimitive::kTriangle;
		slot.mesh.mesh_index = primitive_data.mesh_index;
		slot.mesh.primitive_index = primitive_data.primitive_index;

		if (primitive_data.material_index >= 0 && static_cast<size_t>(primitive_data.material_index) < loaded_model.materials.size())
		{
			const asset::LoadedMaterialData& material_data = loaded_model.materials[static_cast<size_t>(primitive_data.material_index)];
			if (!material_data.name.empty())
			{
				slot.material.name = material_data.name;
			}
			else
			{
				slot.material.name = "gltf_material_" + std::to_string(primitive_data.material_index);
			}
		}
		else
		{
			slot.material.name = "default";
		}
	};

	if (use_node_transforms)
	{
		for (const asset::LoadedMeshInstance& instance : loaded_model.mesh_instances)
		{
			for (const asset::LoadedPrimitiveData& primitive : loaded_model.primitives)
			{
				if (primitive.mesh_index == instance.mesh_index)
				{
					add_slot(primitive, instance.transform, instance.node_index);
				}
			}
		}
	}
	else
	{
		for (const asset::LoadedPrimitiveData& primitive : loaded_model.primitives)
		{
			add_slot(primitive, math::Matrix4x4::identity(), asset::ModelNode::kNoParent);
		}
	}

	if (!mesh_renderer.hasMeshSlots())
	{
		scene::MeshSlot& slot = mesh_renderer.addMeshSlot();
		slot.mesh.resource_path = resource_path;
		slot.mesh.primitive = EMeshPrimitive::kTriangle;
		slot.material.name = "default";
	}

	if (use_node_transforms)
	{
		for (const auto& [node_index, transform] : entry.node_transforms)
		{
			if (node_index < loaded_model.nodes.size())
			{
				actor->setModelNodeTransform(node_index, transform);
			}
		}
	}
	scene.addActor(actor);
	return actor;
}


static std::unique_ptr<Scene> loadSceneFromJsonText(
	std::string_view json_text,
	const std::string& scene_file_path,
	const std::string& data_root_path,
	ResourceManager* external_resources,
	platform::IInput* input)
{
	std::string scene_name = extractStringValue(json_text, "name");
	if (scene_name.empty())
	{
		scene_name = "scene";
	}

	std::unique_ptr<Scene> scene = std::make_unique<Scene>(scene_name);
	ResourceManager& resource_manager = external_resources ? *external_resources : scene->getResourceManager();

	math::Vector3 camera_eye(0.0f, 0.0f, -2.0f);
	math::Vector3 camera_target(0.0f, 0.0f, 0.0f);
	math::Vector3 camera_up(0.0f, 1.0f, 0.0f);
	float camera_fov_degrees = 60.0f;
	float camera_aspect = 16.0f / 9.0f;
	float camera_near = 0.1f;
	float camera_far = 100.0f;

	const std::string camera_object_text = extractObjectValue(json_text, "camera");
	std::string camera_type_str;
	if (!camera_object_text.empty())
	{
		extractVector3Value(camera_object_text, "eye", camera_eye);
		extractVector3Value(camera_object_text, "target", camera_target);
		extractVector3Value(camera_object_text, "up", camera_up);
		extractNumberValue(camera_object_text, "fov_degrees", camera_fov_degrees);
		extractNumberValue(camera_object_text, "aspect", camera_aspect);
		extractNumberValue(camera_object_text, "near", camera_near);
		extractNumberValue(camera_object_text, "far", camera_far);
		camera_type_str = extractStringValue(camera_object_text, "type");
	}

	// Determine camera type
	ECameraType camera_type = ECameraType::kBase;
	if (camera_type_str == "fps")
	{
		camera_type = ECameraType::kFps;
	}

	// Create camera of appropriate type
	std::unique_ptr<Camera> camera;
	if (camera_type == ECameraType::kFps && input != nullptr)
	{
		camera = std::make_unique<FpsCamera>(*input);
	}
	else
	{
		camera = std::make_unique<Camera>();
	}

	camera->setLookAt(camera_eye, camera_target, camera_up);
	camera->setPerspective(math::radians(camera_fov_degrees), camera_aspect, camera_near, camera_far);
	scene->setCamera(std::move(camera));

	const std::string environment_path = extractStringValue(json_text, "environment");
	if (!environment_path.empty())
	{
		const std::string data_root = data_root_path.empty() ? kDataDirectory : data_root_path;
		scene->setEnvironmentPath(data_root + "/" + environment_path);
	}

	scene->setDirectionalSkySun(extractStringValue(json_text, "sky_sun") == "follow_light");
	float exposure_ev = 0.0f;
	if (extractNumberValue(json_text, "exposure_ev", exposure_ev) && std::isfinite(exposure_ev))
	{
		scene->setExposureEv(std::clamp(exposure_ev, kMinExposureEv, kMaxExposureEv));
	}
	float diffuse_ibl_intensity = 1.0f;
	if (extractNumberValue(json_text, "diffuse_ibl_intensity", diffuse_ibl_intensity) && std::isfinite(diffuse_ibl_intensity))
	{
		scene->setDiffuseIblIntensity(std::clamp(diffuse_ibl_intensity, 0.0f, kMaxDiffuseIblIntensity));
	}

	const std::string light_object = extractObjectValue(json_text, "directional_light");
	if (!light_object.empty())
	{
		DirectionalLight& light = scene->getDirectionalLight();
		extractBoolValue(light_object, "enabled", light.enabled);
		extractVector3Value(light_object, "direction_to_light", light.direction_to_light);
		extractVector3Value(light_object, "color", light.color);
		extractNumberValue(light_object, "intensity", light.intensity);
		float intensity_lux = 0.0f;
		if (extractNumberValue(light_object, "intensity_lux", intensity_lux) && std::isfinite(intensity_lux) && intensity_lux >= 0.0f)
		{
			light.intensity = intensity_lux;
			light.use_lux = true;
		}
		extractVector3Value(light_object, "shadow_center", light.shadow_center);
		float shadow_width = light.shadow_width;
		if (extractNumberValue(light_object, "shadow_width", shadow_width) && shadow_width > 0.0f && std::isfinite(shadow_width))
		{
			light.shadow_width = shadow_width;
		}
		float cascade_distance = light.cascade_shadow_distance;
		if (extractNumberValue(light_object, "cascade_shadow_distance", cascade_distance) && std::isfinite(cascade_distance) && cascade_distance >= 0.0f)
		{
			light.cascade_shadow_distance = cascade_distance;
		}
		if (extractStringValue(light_object, "shadow_filter") == "pcss")
		{
			light.shadow_filter = EShadowFilter::kPcss;
		}
		float angular_radius = light.shadow_light_angular_radius_degrees;
		if (extractNumberValue(light_object, "shadow_light_angular_radius_degrees", angular_radius) && std::isfinite(angular_radius))
		{
			light.shadow_light_angular_radius_degrees = std::clamp(angular_radius, 0.0f, kMaxShadowLightAngularRadiusDegrees);
		}
		float depth_bias = light.shadow_depth_bias;
		if (extractNumberValue(light_object, "shadow_depth_bias", depth_bias) && std::isfinite(depth_bias) && depth_bias >= 0.0f)
		{
			light.shadow_depth_bias = depth_bias;
		}
		float normal_bias = light.shadow_normal_bias;
		if (extractNumberValue(light_object, "shadow_normal_bias", normal_bias) && std::isfinite(normal_bias) && normal_bias >= 0.0f)
		{
			light.shadow_normal_bias = normal_bias;
		}
	}

	const std::vector<std::string> point_light_objects = extractObjectsArray(json_text, "point_lights");
	std::vector<PointLight>& point_lights = scene->getPointLights();
	for (const std::string& light_object : point_light_objects)
	{
		if (point_lights.size() == kMaxPointLights)
		{
			break;
		}

		PointLight& light = point_lights.emplace_back();
		extractBoolValue(light_object, "enabled", light.enabled);
		extractVector3Value(light_object, "position", light.position);
		extractVector3Value(light_object, "color", light.color);
		extractNumberValue(light_object, "intensity", light.intensity);
		extractNumberValue(light_object, "radius", light.radius);
	}

	const std::string scene_path = extractStringValue(json_text, "scene_path");
	std::vector<SceneModelEntry> model_entries = extractModelEntries(json_text);

	if (model_entries.empty() && json_text.find("\"models\"") == std::string_view::npos)
	{
		const std::string model_name = extractStringValue(json_text, "model_name");
		const std::string model_path = extractStringValue(json_text, "model_path");
		const std::string legacy_model = extractStringValue(json_text, "model");

		SceneModelEntry entry;
		if (!model_name.empty())
		{
			entry.model_name = model_name;
		}
		else
		{
			entry.model_name = !model_path.empty() ? model_path : legacy_model;
		}

		if (!entry.model_name.empty())
		{
			model_entries.push_back(entry);
		}
	}

	for (const SceneModelEntry& model_entry : model_entries)
	{
		const std::string resolved_model_path = model_entry.model_path.empty()
			? resolveModelPath(scene_path, model_entry.model_name, data_root_path) : model_entry.model_path;
		const std::string resolved_model_name = model_entry.model_name;
		const asset::LoadedModelData& loaded_model = resource_manager.getOrLoadModel(resolved_model_name, resolved_model_path);

		math::Transform model_transform = math::Transform::identity();
		model_transform.position = model_entry.position;
		model_transform.scale = model_entry.scale;
		model_transform.rotation = math::Quaternion::fromEuler(
			math::radians(model_entry.rotation_euler_degrees.x),
			math::radians(model_entry.rotation_euler_degrees.y),
			math::radians(model_entry.rotation_euler_degrees.z));

		addActorsFromLoadedModel(*scene, loaded_model, resolved_model_path, model_transform, model_entry,
			model_entry.actor_name.empty() ? "gltf_actor" : model_entry.actor_name);
	}

	if (scene->getStaticMeshActors().empty() && json_text.find("\"models\"") == std::string_view::npos)
	{
		scene->addActor(std::make_shared<RotatingActor>("main_actor", math::Vector3(0.0f, 1.0f, 0.0f)));
	}

	return scene;
}


std::vector<std::string> SceneLoader::listSceneNames(const std::string& data_root_path)
{
	std::vector<std::string> scene_names;
	std::error_code error;
	const std::filesystem::directory_iterator end;
	for (std::filesystem::directory_iterator entry(resolveScenesDirectory(data_root_path), error);
		!error && entry != end; entry.increment(error))
	{
		const std::string scene_name = entry->path().filename().string();
		std::error_code file_error;
		if (std::filesystem::is_regular_file(resolveSceneFilePath(scene_name, data_root_path), file_error))
		{
			scene_names.push_back(scene_name);
		}
	}
	std::sort(scene_names.begin(), scene_names.end());
	return scene_names;
}


static std::unique_ptr<Scene> loadSceneFile(const std::string& scene_name, const std::string& data_root_path,
	ResourceManager* external_resources, platform::IInput* input)
{
	const std::string scene_file_path = resolveSceneFilePath(scene_name, data_root_path);
	if (scene_file_path.empty())
	{
		return nullptr;
	}

	const std::string json_text = readTextFile(scene_file_path);
	if (json_text.empty())
	{
		return nullptr;
	}

	const nlohmann::json document = nlohmann::json::parse(json_text, nullptr, false);
	if (!document.is_object())
	{
		LOG_ERROR("Scene", "Scene file '{}' must contain a valid JSON object.", scene_file_path);
		return nullptr;
	}

	return loadSceneFromJsonText(json_text, scene_file_path, data_root_path, external_resources, input);
}


std::unique_ptr<Scene> SceneLoader::loadFromFile(const std::string& scene_name, const std::string& data_root_path, platform::IInput* input)
{
	return loadSceneFile(scene_name, data_root_path, nullptr, input);
}


std::unique_ptr<Scene> SceneLoader::loadFromFile(const std::string& scene_name, ResourceManager& resource_manager,
	const std::string& data_root_path, platform::IInput* input)
{
	return loadSceneFile(scene_name, data_root_path, &resource_manager, input);
}


ModelImportResult SceneLoader::addModel(Scene& scene, const std::string& model_path, const std::string& actor_name,
	EModelImportMode mode)
{
	const asset::LoadedModelData& loaded_model = scene.getResourceManager().getOrLoadModel(actor_name, model_path);
	if (loaded_model.primitives.empty())
	{
		return {};
	}

	SceneModelEntry entry;
	entry.use_gltf_node_transforms = true;
	ModelImportResult result;
	result.actor = addActorsFromLoadedModel(scene, loaded_model, model_path, math::Transform::identity(), entry, actor_name);
	if (!result.actor || mode == EModelImportMode::kModelOnly)
	{
		return result;
	}

	if (!loaded_model.perspective_cameras.empty())
	{
		const asset::LoadedPerspectiveCamera& imported = loaded_model.perspective_cameras.front();
		Camera& camera = scene.getCamera();
		const float aspect = imported.aspect > 0.0f ? imported.aspect : camera.getAspect();
		const float far_plane = std::isfinite(imported.far_plane) && imported.far_plane > imported.near_plane
			? imported.far_plane : std::max(camera.getFarPlane(), imported.near_plane * 2.0f);
		camera.setLookAt(imported.position, imported.position + imported.forward, imported.up);
		camera.setPerspective(imported.fov_y, aspect, imported.near_plane, far_plane);
		result.imported_camera = true;
	}

	if (!loaded_model.directional_lights.empty())
	{
		const asset::LoadedDirectionalLight& imported = loaded_model.directional_lights.front();
		DirectionalLight& light = scene.getDirectionalLight();
		light.direction_to_light = imported.direction_to_light;
		light.color = imported.color;
		light.intensity = imported.intensity_lux;
		light.use_lux = true;
		result.imported_directional_light = true;
	}

	return result;
}


void SceneLoader::populateSceneActorsFromGltf(Scene& scene, const std::string& gltf_file_path)
{
	populateSceneActorsFromGltf(scene, gltf_file_path, scene.getResourceManager());
}


void SceneLoader::populateSceneActorsFromGltf(Scene& scene, const std::string& gltf_file_path, ResourceManager& resource_manager)
{
	const asset::LoadedModelData& loaded_model = resource_manager.getOrLoadModel(gltf_file_path, gltf_file_path);
	addActorsFromLoadedModel(scene, loaded_model, gltf_file_path, math::Transform::identity(), SceneModelEntry{});
}

}  // namespace scene
