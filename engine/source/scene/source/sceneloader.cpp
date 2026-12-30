#include "engine/scene/sceneloader.h"
#include <engine/scene/sceneproducts.h>
#include "engine/scene/sceneformat.h"
#include "engine/scene/resourcemanager.h"
#include "engine/scene/common.h"
#include "engine/scene/scene.h"
#include "engine/scene/camera.h"
#include "engine/scene/fpscamera.h"
#include "engine/scene/foliage.h"
#include "engine/scene/terrain.h"

#include "actor.hpp"
#include "cookedscene.hpp"
#include "../../../third_party/tinygltf/source/json.hpp"
#include <engine/asset/scenereferences.h>
#include <engine/asset/sceneasset.h>

#include <engine/math/math_utils.h>
#include <engine/core/asset/modelloader.h>
#include <engine/core/asset/texturemips.h>
#include <engine/core/utility/log.h>
#include <engine/core/utility/profiler.h>
#include <engine/core/utility/utility.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <sstream>
#include <string>
#include <utility>
#include <vector>


namespace scene {

struct SceneModelEntry
{
	std::optional<ObjectIdentity> identity;
	asset::AssetId asset_id;
	std::optional<size_t> batch_slot;
	EMeshRole role = EMeshRole::kSurface;
	uint32_t material_product = 0;
	std::string model_name;
	std::string model_path;
	std::string actor_name;
	std::map<uint32_t, ModelNodeTransformOverride> node_transforms;
	EMobility mobility = EMobility::kStatic;
	std::vector<uint32_t> movable_nodes;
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
			std::make_shared<OscillatingMeshActor>(getTransform().position, amplitude_, period_seconds_);
		return copyMeshStateTo(*actor) ? actor : nullptr;
	}

	void update(double dt) override
	{
		elapsed_seconds_ = std::fmod(elapsed_seconds_ + dt, period_seconds_);
		const float phase = static_cast<float>(elapsed_seconds_ / period_seconds_) * math::constants::kTwoPi;
		setPosition(base_position_ + amplitude_ * std::sin(phase));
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


static std::string resolveSceneFilePath(const std::string& scene_name, const std::string& data_root_path)
{
	if (scene_name.empty())
	{
		return {};
	}

	const auto root = asset::assetPath(data_root_path.empty() ? kDataDirectory : data_root_path);
	const auto name = asset::assetPath(scene_name);
	const auto relative = asset::sceneRelativePath(root, name);
	if (asset::Package::required(root)) return asset::assetPathText(root / asset::kPackageName / relative);
	std::error_code error;
	if (std::filesystem::is_regular_file(root / relative, error)) return asset::assetPathText(root / relative);
	return asset::assetPathText(root / kScenesDirectory / name / asset::assetPath(scene_name + ".json"));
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

	const char* end = text.data() + number_end;
	const auto parsed = std::from_chars(text.data() + number_begin, end, value);
	return parsed.ec == std::errc{} && parsed.ptr == end;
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


static std::string readStringField(const nlohmann::json& object, const char* key)
{
	const auto value = object.find(key);
	return value != object.end() && value->is_string() ? value->get<std::string>() : std::string{};
}


// getSceneFormatError validates both fields before scene construction.
static std::optional<ObjectIdentity> readIdentity(const nlohmann::json& entry)
{
	if (!entry.contains("object_id")) return {};
	return ObjectIdentity{
		asset::Guid::parse(readStringField(entry, "object_id")).value(),
		asset::Guid::parse(readStringField(entry, "component_id")).value()
	};
}


static std::vector<SceneModelEntry> extractModelEntries(const nlohmann::json& document)
{
	std::vector<SceneModelEntry> entries;
	const auto models = document.find("models");
	if (models == document.end() || !models->is_array())
	{
		return entries;
	}
	for (size_t index = 0; index < models->size(); ++index)
	{
		const auto& model = (*models)[index];
		const std::string model_object = model.dump();
		SceneModelEntry entry;
		entry.identity = readIdentity(model);
		entry.asset_id.guid = asset::Guid::parse(readStringField(model, "asset_id")).value_or(asset::Guid{});
		entry.asset_id.sub_id = model.value("mesh_id", 0u);
		entry.material_product = model.value("material_id", 0u);
		if (readStringField(model, "render_role") == "mesh_decal") entry.role = EMeshRole::kMeshDecal;
		if (model.contains("batch_slot")) entry.batch_slot = model.at("batch_slot").get<size_t>();
		entry.model_name = readStringField(model, "name");
		entry.model_path = readStringField(model, "path");
		entry.actor_name = readStringField(model, "actor_name");
		entry.source_index = index;
		if (readStringField(model, "mobility") == "movable")
		{
			entry.mobility = EMobility::kMovable;
		}
		for (const auto& node : extractObjectsArray(model_object, "movable_nodes"))
		{
			float node_index = 0.0f;
			if (extractNumberValue(node, "index", node_index) && node_index >= 0.0f && node_index < 4294967296.0f &&
				std::floor(node_index) == node_index)
			{
				entry.movable_nodes.push_back(static_cast<uint32_t>(node_index));
			}
		}
		entry.use_gltf_node_transforms = readStringField(model, "node_transforms") == "gltf";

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


template<class ActorType = StaticMeshActor>
static std::shared_ptr<StaticMeshActor> createActorFromLoadedModel(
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
		actor = std::make_shared<ActorType>(actor_name);
	}
	actor->setTransform(base_transform);
	if (entry.identity) actor->restoreIdentity(*entry.identity);
	actor->setSourceModelIndex(entry.source_index);
	const bool use_node_transforms = (entry.use_gltf_node_transforms || loaded_model.use_node_transforms_by_default) &&
		!loaded_model.mesh_instances.empty();
	actor->setModelNodes(loaded_model.nodes, use_node_transforms);
	actor->setMobility(entry.mobility);
	for (uint32_t node : entry.movable_nodes)
	{
		actor->setMobility(EMobility::kMovable, node);
	}

	std::vector<scene::MeshSlot> mesh_slots;

#ifndef BOREAL_DEPLOY
	std::vector<math::AABB> primitive_bounds(loaded_model.primitives.size());
	for (size_t index = 0; index < loaded_model.primitives.size(); ++index)
	{
		if (entry.batch_slot && *entry.batch_slot != index) continue;
		for (const asset::LoadedMeshData::Vertex& vertex : loaded_model.primitives[index].mesh_data.vertices)
		{
			primitive_bounds[index].expand({ vertex.position[0], vertex.position[1], vertex.position[2] });
		}
	}
#endif

	const auto add_slot = [&](const asset::LoadedPrimitiveData& primitive_data, const math::Matrix4x4& local_transform, uint32_t node_index)
	{
		scene::MeshSlot& slot = mesh_slots.emplace_back();
		slot.local_transform = local_transform;
		slot.role = entry.role;
		slot.model_node_index = node_index;
#ifndef BOREAL_DEPLOY
		slot.local_bounds = primitive_bounds[static_cast<size_t>(&primitive_data - loaded_model.primitives.data())];
#endif
		slot.mesh.resource_path = resource_path;
		if (entry.asset_id.sub_id)
		{
			slot.mesh.mesh_product = entry.asset_id;
			slot.mesh.material_product = entry.material_product;
		}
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

	if (entry.batch_slot)
	{
		add_slot(loaded_model.primitives[*entry.batch_slot], math::Matrix4x4::identity(), asset::ModelNode::kNoParent);
	}
	else if (use_node_transforms)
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

	if (mesh_slots.empty())
	{
		scene::MeshSlot& slot = mesh_slots.emplace_back();
		slot.mesh.resource_path = resource_path;
		slot.mesh.primitive = EMeshPrimitive::kTriangle;
		slot.material.name = "default";
	}

	actor->setMeshSlots(std::move(mesh_slots));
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
	return actor;
}


static float readFiniteFloat(const nlohmann::json& value, float fallback)
{
	if (!value.is_number())
	{
		return fallback;
	}
	const double number = value.get<double>();
	return std::isfinite(number) && std::abs(number) <= std::numeric_limits<float>::max() ? static_cast<float>(number) : fallback;
}


static std::shared_ptr<const Terrain> readTerrain(const nlohmann::json& definition)
{
	PROFILE_CPU("Load terrain heights");
	const nlohmann::json::const_iterator end = definition.end();
	const nlohmann::json::const_iterator version = definition.find("version");
	const nlohmann::json::const_iterator chunks = definition.find("chunks_per_axis");
	const nlohmann::json::const_iterator cells = definition.find("cells_per_chunk");
	const nlohmann::json::const_iterator size = definition.find("cell_size");
	if (version == end || chunks == end || cells == end || size == end ||
		(*chunks != Terrain::kChunksPerAxis && *chunks != Terrain::kLargeChunksPerAxis) ||
		*cells != Terrain::kCellsPerChunk || *size != Terrain::kCellSize)
	{
		return nullptr;
	}
	const Terrain::ESize terrain_size = *chunks == Terrain::kLargeChunksPerAxis ? Terrain::ESize::k128Meters : Terrain::ESize::k64Meters;
	const uint32_t side = Terrain::samplesPerAxis(terrain_size);
	const uint32_t count = side * side;
	if (*version == Terrain::kFlatFileVersion && definition.size() == 4)
	{
		return std::make_shared<const Terrain>(terrain_size);
	}

	const nlohmann::json::const_iterator heights = definition.find("samples");
	const bool has_exposure = *version == Terrain::kCoverageFileVersion;
	if ((!has_exposure && *version != Terrain::kFileVersion) || definition.size() != (has_exposure ? 6 : 5) || heights == end ||
		!heights->is_array() || heights->size() > count)
	{
		return nullptr;
	}
	std::vector<Terrain::HeightSample> samples;
	samples.reserve(heights->size());
	for (const nlohmann::json& height : *heights)
	{
		if (!height.is_array() || height.size() != 2 || !height[0].is_number_integer())
		{
			return nullptr;
		}
		const uint64_t index = height[0].get<uint64_t>();
		if (index >= count)
		{
			return nullptr;
		}
		samples.push_back({ static_cast<uint32_t>(index), readFiniteFloat(height[1], 0.0f) });
	}
	std::vector<Terrain::ExposureSample> exposure;
	if (has_exposure)
	{
		const nlohmann::json::const_iterator mask = definition.find("exposure");
		if (mask == end || !mask->is_array() || mask->size() > count)
		{
			return nullptr;
		}
		exposure.reserve(mask->size());
		for (const nlohmann::json& value : *mask)
		{
			if (!value.is_array() || value.size() != 2 || !value[0].is_number_unsigned() || !value[1].is_number_unsigned())
			{
				return nullptr;
			}
			const uint64_t index = value[0].get<uint64_t>();
			const uint64_t amount = value[1].get<uint64_t>();
			if (index >= count || amount == 0 || amount > 255)
			{
				return nullptr;
			}
			exposure.push_back({ static_cast<uint32_t>(index), static_cast<uint8_t>(amount) });
		}
	}
	return Terrain::createFromSamples(samples, exposure, terrain_size);
}


struct ResolvedDataAsset
{
	std::filesystem::path absolute;
	std::filesystem::path relative;
};


static ResolvedDataAsset resolveDataAsset(const std::string& data_root_path, const std::string& asset_path)
{
	const std::filesystem::path relative(utility::translateStringToWString(asset_path));
	if (relative.empty() || relative.has_root_path())
	{
		return {};
	}

	std::error_code error;
	const std::filesystem::path data_root(utility::translateStringToWString(data_root_path.empty() ? "data" : data_root_path));
	const std::filesystem::path root = std::filesystem::weakly_canonical(data_root, error);
	if (error)
	{
		return {};
	}
	const std::filesystem::path path = std::filesystem::weakly_canonical(root / relative, error);
	if (error)
	{
		return {};
	}
	const std::filesystem::path in_project = path.lexically_relative(root);
	if (in_project.empty() || in_project == L"." || *in_project.begin() == L"..")
	{
		return {};
	}
	return { path, in_project };
}


static bool readTerrainMaterial(Scene& scene, const nlohmann::json& definition, const std::string& data_root_path, bool cover)
{
	const nlohmann::json::const_iterator asset = definition.find("asset");
	const nlohmann::json::const_iterator tile_size = definition.find("tile_size_meters");
	if (asset == definition.end() || !asset->is_string() || tile_size == definition.end())
	{
		return false;
	}
	const ResolvedDataAsset path = resolveDataAsset(data_root_path, asset->get_ref<const std::string&>());
	if (path.absolute.empty())
	{
		return false;
	}
	TerrainMaterial material{ utility::translateWStringToString(path.absolute.generic_wstring()), readFiniteFloat(*tile_size, 0.0f) };
	return cover ? scene.setTerrainCover(std::move(material), true) : scene.setTerrainMaterial(std::move(material), true);
}


static bool readFoliage(Scene& scene, ResourceManager& resource_manager, const nlohmann::json& definition, const std::string& data_root_path)
{
	const nlohmann::json::const_iterator end = definition.end();
	const nlohmann::json::const_iterator asset = definition.find("asset");
	const nlohmann::json::const_iterator entries = definition.find("instances");
	if (asset == end || !asset->is_string() || entries == end || !entries->is_array() || entries->size() > kMaxFoliageInstances)
	{
		return false;
	}
	std::vector<FoliageInstance> instances;
	instances.reserve(entries->size());
	constexpr float kInvalid = std::numeric_limits<float>::quiet_NaN();
	for (const nlohmann::json& entry : *entries)
	{
		if (!entry.is_array() || entry.size() != 4)
		{
			return false;
		}
		const FoliageInstance instance{ { readFiniteFloat(entry[0], kInvalid), readFiniteFloat(entry[1], kInvalid) },
			readFiniteFloat(entry[2], kInvalid), readFiniteFloat(entry[3], kInvalid) };
		if (!std::isfinite(instance.position.x) || !std::isfinite(instance.position.y) ||
			!std::isfinite(instance.scale) || instance.scale <= 0.0f || !std::isfinite(instance.yaw_radians))
		{
			return false;
		}
		instances.push_back(instance);
	}
	std::shared_ptr<FoliageLayer> layer = SceneLoader::createFoliageLayer(
		resource_manager, data_root_path, asset->get_ref<const std::string&>(), true);
	if (!layer)
	{
		return false;
	}
	if (!layer->model)
	{
		LOG_WARNING("Scene", "Foliage model '{}' is unavailable. Preserving saved instances.", layer->model_path);
	}
	layer->instances = std::move(instances);
	scene.setFoliage(std::move(layer));
	return true;
}


static FogSettings readFogSettings(const nlohmann::json& object)
{
	FogSettings fog;
	const auto read_number = [&object](const char* key, float fallback)
	{
		const nlohmann::json::const_iterator value = object.find(key);
		return value == object.end() ? fallback : readFiniteFloat(*value, fallback);
	};
	const nlohmann::json::const_iterator enabled = object.find("enabled");
	if (enabled != object.end() && enabled->is_boolean())
	{
		fog.enabled = enabled->get<bool>();
	}
	fog.density = std::max(read_number("density", fog.density), 0.0f);
	fog.base_height = read_number("base_height", fog.base_height);
	fog.height_falloff = std::max(read_number("height_falloff", fog.height_falloff), 0.0f);
	const nlohmann::json::const_iterator color = object.find("color");
	if (color != object.end() && color->is_array() && color->size() == 3)
	{
		fog.color.x = std::max(readFiniteFloat((*color)[0], fog.color.x), 0.0f);
		fog.color.y = std::max(readFiniteFloat((*color)[1], fog.color.y), 0.0f);
		fog.color.z = std::max(readFiniteFloat((*color)[2], fog.color.z), 0.0f);
	}
	return fog;
}


static bool loadTransformGroups(Scene& scene, const nlohmann::json& document)
{
	const auto groups = document.find("transform_groups");
	if (groups != document.end())
	{
		if (!groups->is_array()) return false;
		for (const auto& entry : *groups)
		{
			if (!entry.is_object()) return false;
			const auto id = asset::Guid::parse(readStringField(entry, "object_id"));
			const auto position = entry.find("position");
			const auto rotation = entry.find("rotation_xyzw");
			const auto scale = entry.find("scale");
			const auto numeric = [](const auto& values, size_t size)
			{
				return values.is_array() && values.size() == size &&
					std::all_of(values.begin(), values.end(), [](const auto& value) { return value.is_number(); });
			};
			if (!id || position == entry.end() || !numeric(*position, 3) ||
				rotation == entry.end() || !numeric(*rotation, 4) || scale == entry.end() || !scale->is_number()) return false;
			const float s = scale->get<float>();
			const math::Transform world{
				{ position->at(0).get<float>(), position->at(1).get<float>(), position->at(2).get<float>() },
				{ rotation->at(0).get<float>(), rotation->at(1).get<float>(), rotation->at(2).get<float>(), rotation->at(3).get<float>() },
				{ s, s, s }
			};
			if (!scene.addGroup({ *id, readStringField(entry, "name"), world, {} })) return false;
		}
	}

	// Resolve only after all pivots and leaves exist. File order does not define ancestry.
	for (const char* key : { "transform_groups", "models", "point_lights", "area_lights" })
	{
		const auto entries = document.find(key);
		if (entries == document.end()) continue;
		for (const auto& entry : *entries)
		{
			if (!entry.contains("parent_id")) continue;
			const auto child = asset::Guid::parse(readStringField(entry, "object_id"));
			const auto parent = asset::Guid::parse(readStringField(entry, "parent_id"));
			if (!child || !parent || !scene.setParent(*child, *parent)) return false;
		}
	}
	return true;
}


static std::unique_ptr<Scene> loadSceneFromJsonText(
	std::string_view json_text,
	const nlohmann::json& document,
	const std::string& data_root_path,
	ResourceManager* external_resources,
	platform::IInput* input, const std::shared_ptr<const CpuAssetCache>& cache, CookedScene* cooked)
{
	std::string scene_name = readStringField(document, "name");
	if (scene_name.empty())
	{
		scene_name = "scene";
	}

	std::unique_ptr<Scene> scene = std::make_unique<Scene>(scene_name);
	scene->getResourceManager().setCpuAssetCache(cache);
	ResourceManager& resource_manager = external_resources ? *external_resources : scene->getResourceManager();

	math::Vector3 camera_eye(0.0f, 0.0f, -2.0f);
	math::Vector3 camera_target(0.0f, 0.0f, 0.0f);
	math::Vector3 camera_up(0.0f, 1.0f, 0.0f);
	float camera_fov_degrees = 60.0f;
	float camera_aspect = 16.0f / 9.0f;
	float camera_near = 0.1f;
	float camera_far = 100.0f;
	float camera_move_speed = -1.0f;

	const nlohmann::json::const_iterator camera_entry = document.find("camera");
	const bool has_camera = camera_entry == document.end() || !camera_entry->is_null();
	std::string camera_type_str;
	if (camera_entry != document.end() && camera_entry->is_object())
	{
		const std::string camera_object_text = camera_entry->dump();
		extractVector3Value(camera_object_text, "eye", camera_eye);
		extractVector3Value(camera_object_text, "target", camera_target);
		extractVector3Value(camera_object_text, "up", camera_up);
		extractNumberValue(camera_object_text, "fov_degrees", camera_fov_degrees);
		extractNumberValue(camera_object_text, "aspect", camera_aspect);
		extractNumberValue(camera_object_text, "near", camera_near);
		extractNumberValue(camera_object_text, "far", camera_far);
		camera_type_str = extractStringValue(camera_object_text, "type");
		const nlohmann::json::const_iterator move_speed = camera_entry->find("move_speed");
		if (move_speed != camera_entry->end())
		{
			camera_move_speed = readFiniteFloat(*move_speed, camera_move_speed);
		}
	}

	// Determine camera type
	ECameraType camera_type = ECameraType::kBase;
	if (camera_type_str == "fps" || !has_camera)
	{
		camera_type = ECameraType::kFps;
	}

	// Create camera of appropriate type
	std::unique_ptr<Camera> camera;
	if (camera_type == ECameraType::kFps && input != nullptr)
	{
		std::unique_ptr<FpsCamera> fps_camera = std::make_unique<FpsCamera>(*input);
		if (camera_move_speed >= 0.0f)
		{
			fps_camera->setMoveSpeed(camera_move_speed);
		}
		camera = std::move(fps_camera);
	}
	else
	{
		camera = std::make_unique<Camera>();
	}

	camera->setLookAt(camera_eye, camera_target, camera_up);
	camera->setPerspective(math::radians(camera_fov_degrees), camera_aspect, camera_near, camera_far);
	scene->setCamera(std::move(camera));
	scene->setHasCamera(has_camera);

	const std::string environment_path = readStringField(document, "environment");
	if (!environment_path.empty())
	{
		const std::string data_root = data_root_path.empty() ? kDataDirectory : data_root_path;
		scene->setEnvironmentPath(data_root + "/" + environment_path);
	}

	scene->setShowSunDisk(extractStringValue(json_text, "sky_sun") != "off");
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
	const nlohmann::json::const_iterator point_shadow_budget = document.find("point_shadow_map_budget");
	if (point_shadow_budget != document.end() && point_shadow_budget->is_number_unsigned())
	{
		const uint64_t budget = point_shadow_budget->get<uint64_t>();
		scene->setPointShadowMapBudget(static_cast<uint32_t>(std::min<uint64_t>(budget, kMaxPointShadowMaps)));
	}

	const nlohmann::json::const_iterator light_entry = document.find("directional_light");
	scene->setHasDirectionalLight(light_entry == document.end() || !light_entry->is_null());
	if (light_entry != document.end() && light_entry->is_object())
	{
		const std::string light_object = light_entry->dump();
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
		if (extractNumberValue(light_object, "cascade_shadow_distance", cascade_distance) &&
			std::isfinite(cascade_distance) && cascade_distance >= 0.0f)
		{
			light.cascade_shadow_distance = cascade_distance;
		}
		const std::string shadow_filter = extractStringValue(light_object, "shadow_filter");
		if (shadow_filter == "pcf")
		{
			light.shadow_filter = EShadowFilter::kPcf;
		}
		else if (shadow_filter == "pcss")
		{
			light.shadow_filter = EShadowFilter::kPcss;
		}
		else if (shadow_filter == "unfiltered")
		{
			light.shadow_filter = EShadowFilter::kUnfiltered;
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

	const nlohmann::json::const_iterator fog_entry = document.find("fog");
	if (fog_entry != document.end() && fog_entry->is_object())
	{
		scene->getFog() = readFogSettings(*fog_entry);
		scene->setHasFog(true);
	}

	const std::string scene_path = readStringField(document, "scene_path");
	std::vector<SceneModelEntry> model_entries = extractModelEntries(document);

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
		if (cooked)
		{
			const auto it = cooked->models.find(resolved_model_path);
			if (it == cooked->models.end()) return nullptr;
			if (!it->second.primitives.empty())
			{
				const asset::AssetId id = model_entry.batch_slot ? asset::AssetId{ model_entry.asset_id.guid } : model_entry.asset_id;
				resource_manager.registerCookedModel(resolved_model_path, id, std::move(it->second));
			}
		}
		const std::string resolved_model_name = model_entry.model_name;
		const auto& loaded_model = resource_manager.getOrLoadModel(resolved_model_name, resolved_model_path, model_entry.asset_id);
		if (loaded_model.primitives.empty())
		{
			LOG_ERROR("Scene", "Could not load model '{}' for scene '{}'.", resolved_model_path, scene_name);
			return nullptr;
		}
		if (model_entry.batch_slot && *model_entry.batch_slot >= loaded_model.primitives.size())
		{
			LOG_ERROR("Scene", "Invalid mesh slot for model '{}' in scene '{}'.", resolved_model_path, scene_name);
			return nullptr;
		}

		math::Transform model_transform = math::Transform::identity();
		model_transform.position = model_entry.position;
		model_transform.scale = model_entry.scale;
		model_transform.rotation = math::Quaternion::fromEuler(
			math::radians(model_entry.rotation_euler_degrees.x),
			math::radians(model_entry.rotation_euler_degrees.y),
			math::radians(model_entry.rotation_euler_degrees.z));

		scene->addActor(createActorFromLoadedModel(loaded_model, resolved_model_path, model_transform, model_entry,
			model_entry.actor_name.empty() ? "gltf_actor" : model_entry.actor_name));
	}

	if (scene->getStaticMeshActors().empty() && json_text.find("\"models\"") == std::string_view::npos)
	{
		const ResolvedDataAsset fallback = resolveDataAsset(data_root_path, "rabbit.glb");
		std::error_code error;
		std::shared_ptr<StaticMeshActor> actor;
		if (std::filesystem::is_regular_file(fallback.absolute, error))
		{
			const std::string path = utility::translateWStringToString(fallback.absolute.wstring());
			const asset::LoadedModelData& model = resource_manager.getOrLoadModel("rabbit.glb", path);
			if (!model.primitives.empty())
			{
				actor = createActorFromLoadedModel<RotatingActor>(model, path, math::Transform::identity(), {}, "main_actor");
			}
		}
		if (!actor)
		{
			actor = std::make_shared<RotatingActor>("main_actor");
		}
		scene->addActor(std::move(actor));
	}

	const auto lights = [&](const char* name) -> const nlohmann::json&
	{
		static const auto empty = nlohmann::json::array();
		const auto group = document.find(name);
		return group != document.end() && group->is_array() ? *group : empty;
	};
	const auto attach = [&](auto& light, const nlohmann::json& entry)
	{
		if (!entry.contains("owner_id")) return scene->insertLight(light);
		const auto owner = asset::Guid::parse(readStringField(entry, "owner_id"));
		const auto component = asset::Guid::parse(readStringField(entry, "component_id"));
		if (!owner || !component) return false;
		auto* actor = dynamic_cast<StaticMeshActor*>(scene->findActor(*owner));
		light.identity = { *owner, *component };
		return actor && actor->addLight(light) != nullptr;
	};
	size_t point_count = 0;
	for (const auto& entry : lights("point_lights"))
	{
		if (point_count == kMaxPointLights) return nullptr;

		if (!entry.is_object()) continue;
		const auto light_object = entry.dump();
		PointLight light;
		if (const auto identity = readIdentity(entry)) light.identity = *identity;
		extractBoolValue(light_object, "enabled", light.enabled);
		extractBoolValue(light_object, "casts_shadows", light.casts_shadows);
		extractVector3Value(light_object, "position", light.position);
		extractVector3Value(light_object, "color", light.color);
		extractNumberValue(light_object, "intensity", light.intensity);
		extractNumberValue(light_object, "radius", light.radius);
		float source_radius = 0.0f;
		if (extractNumberValue(light_object, "source_radius", source_radius) && std::isfinite(source_radius))
		{
			light.source_radius = std::max(source_radius, 0.0f);
		}
		if (!attach(light, entry)) return nullptr;
		++point_count;
	}

	for (const auto& entry : lights("area_lights"))
	{
		if (!entry.is_object()) continue;
		const auto light_object = entry.dump();
		AreaLight light;
		if (const auto identity = readIdentity(entry)) light.identity = *identity;
		extractBoolValue(light_object, "enabled", light.enabled);
		extractVector3Value(light_object, "position", light.position);
		extractVector3Value(light_object, "rotation_degrees", light.rotation_degrees);
		extractVector3Value(light_object, "color", light.color);
		extractNumberValue(light_object, "width", light.width);
		extractNumberValue(light_object, "height", light.height);
		extractNumberValue(light_object, "intensity", light.intensity);
		if (!attach(light, entry)) return nullptr;
	}

	if (!loadTransformGroups(*scene, document))
	{
		LOG_ERROR("Scene", "Invalid transform group or parent link in scene '{}'.", scene_name);
		return nullptr;
	}
	return scene;
}


std::vector<std::string> SceneLoader::listSceneNames(const std::string& data_root_path)
{
	std::vector<std::string> scene_names;
	const auto root = asset::assetPath(data_root_path.empty() ? kDataDirectory : data_root_path);
	if (asset::Package::required(root))
	{
		if (const auto package = asset::Package::open(root / asset::kPackageName))
		{
			for (const auto& entry : package->entries())
			{
				if (entry.first.extension() == L".bscene") scene_names.push_back(asset::assetPathText(entry.first.stem()));
			}
		}
		return scene_names;
	}
	std::error_code error;
	const std::filesystem::directory_iterator end;
	for (std::filesystem::directory_iterator entry(root / kScenesDirectory, error);
		!error && entry != end; entry.increment(error))
	{
		std::error_code file_error;
		if (entry->is_regular_file(file_error) && entry->path().extension() == L".bscene")
		{
			scene_names.push_back(asset::assetPathText(entry->path().stem()));
			continue;
		}
		if (!entry->is_directory(file_error)) continue;
		const std::string scene_name = asset::assetPathText(entry->path().filename());
		if (std::filesystem::is_regular_file(asset::assetPath(resolveSceneFilePath(scene_name, data_root_path)), file_error))
		{
			scene_names.push_back(scene_name);
		}
	}
	std::sort(scene_names.begin(), scene_names.end());
	scene_names.erase(std::unique(scene_names.begin(), scene_names.end()), scene_names.end());
	return scene_names;
}


static std::unique_ptr<Scene> loadSceneFile(const std::string& scene_name, const std::string& data_root_path,
	ResourceManager* external_resources, platform::IInput* input, const std::shared_ptr<const CpuAssetCache>& cache,
	asset::Guid scene_id = {})
{
	std::string scene_file_path = resolveSceneFilePath(scene_name, data_root_path);
	if (scene_file_path.empty() && !scene_id.isValid())
	{
		return nullptr;
	}

	std::optional<CookedScene> cooked;
	std::string json_text;
	nlohmann::json document;
	if (scene_id.isValid() || scene_file_path.ends_with(".bscene"))
	{
		const auto root = asset::assetPath(data_root_path.empty() ? kDataDirectory : data_root_path);
		asset::AssetRegistry registry;
		if (!registry.scan(root, asset::EScanMode::kReadOnly, false))
		{
			LOG_ERROR("Scene", "Could not index cooked assets in '{}'.", data_root_path);
			for (const auto& issue : registry.diagnostics()) LOG_ERROR("Assets", "{}", issue);
			return nullptr;
		}
		if (scene_id.isValid())
		{
			const auto* record = registry.find(scene_id);
			if (!record || record->metadata.type != asset::EAssetType::kScene ||
				_wcsicmp(record->relative_path.extension().c_str(), L".bscene")) return nullptr;
			scene_file_path = asset::assetPathText(registry.root() / record->relative_path);
		}
		const auto product = asset::readSceneAsset(asset::assetPath(scene_file_path));
		if (!product || (scene_id.isValid() && product->id.guid != scene_id) || !(cooked = readCookedScene(registry, *product)))
		{
			LOG_ERROR("Scene", "Invalid cooked scene or unresolved product in '{}'.", scene_file_path);
			return nullptr;
		}
		// readCookedScene validates the stored document before adding internal batch slots.
		document = std::move(cooked->settings);
		json_text = document.dump();
	}
	else
	{
		json_text = readTextFile(scene_file_path);
		if (json_text.empty()) return nullptr;
		document = nlohmann::json::parse(json_text, nullptr, false);
		const std::string format_error = getSceneFormatError(document);
		if (!format_error.empty())
		{
			LOG_ERROR("Scene", "Cannot load '{}'. {}", scene_file_path, format_error);
			return nullptr;
		}
	}

	if (!cooked && asset::hasSceneReferences(document))
	{
		const auto root = asset::assetPath(data_root_path.empty() ? kDataDirectory : data_root_path);
		std::string error;
		if (!asset::resolveSceneReferences(document, root, error))
		{
			LOG_ERROR("Scene", "Cannot resolve '{}'. {}", scene_file_path, error);
			return nullptr;
		}
	}

	std::shared_ptr<const Terrain> terrain;
	const nlohmann::json::const_iterator terrain_entry = document.find("terrain");
	if (terrain_entry != document.end())
	{
		terrain = readTerrain(*terrain_entry);
		if (!terrain)
		{
			LOG_ERROR("Scene", "Scene file '{}' contains an invalid or unsupported terrain definition.", scene_file_path);
			return nullptr;
		}
	}

	std::unique_ptr<Scene> scene = loadSceneFromJsonText(json_text, document, data_root_path, external_resources, input, cache,
		cooked ? &*cooked : nullptr);
#ifdef BOREAL_DEPLOY
	if (scene)
	{
		const std::filesystem::path data_root(utility::translateStringToWString(data_root_path.empty() ? kDataDirectory : data_root_path));
		const std::filesystem::path packaged_textures =
			(asset::Package::required(data_root) ? data_root / asset::kPackageName : data_root) / asset::kPackagedTextureDirectory;
		scene->getResourceManager().setPackagedTextureRoot(packaged_textures);
		if (external_resources)
		{
			external_resources->setPackagedTextureRoot(packaged_textures);
		}
	}
#endif
	if (scene && cooked)
	{
		for (const auto* layer : { "terrain_material", "terrain_cover", "foliage" })
		{
			if (!document.contains(layer)) continue;
			const auto& entry = document.at(layer);
			const auto relative = readStringField(entry, "asset");
			const auto resolved = resolveDataAsset(data_root_path, relative);
			if (resolved.absolute.empty()) return nullptr;
			const auto absolute = asset::assetPathText(resolved.absolute);
			const bool foliage = std::string_view(layer) == "foliage";
			const auto key = foliage ? absolute : ResourceManager::terrainMaterialResourceKey(absolute);
			const auto id = asset::Guid::parse(readStringField(entry, "asset_id"));
			const auto model = cooked->models.find(foliage ? absolute : relative);
			if (!id || model == cooked->models.end()) return nullptr;
			auto& resources = foliage && external_resources ? *external_resources : scene->getResourceManager();
			if (!model->second.materials.empty() || !model->second.primitives.empty())
			{
				const auto slot = foliage ? entry.value("mesh_id", 0u) : entry.at("material_id").get<uint32_t>();
				resources.registerCookedModel(key, { *id, slot }, std::move(model->second));
			}
		}
	}
	if (scene && terrain)
	{
		scene->setTerrain(std::move(terrain));
		const nlohmann::json::const_iterator material_entry = document.find("terrain_material");
		if (material_entry != document.end() && !readTerrainMaterial(*scene, *material_entry, data_root_path, false))
		{
			if (cooked) return nullptr;
			LOG_WARNING("Scene", "Scene file '{}' contains an invalid terrain material definition.", scene_file_path);
		}
		const nlohmann::json::const_iterator cover_entry = document.find("terrain_cover");
		if (cover_entry != document.end() && !readTerrainMaterial(*scene, *cover_entry, data_root_path, true))
		{
			if (cooked) return nullptr;
			LOG_WARNING("Scene", "Scene file '{}' contains an invalid terrain cover definition.", scene_file_path);
		}
	}
	const nlohmann::json::const_iterator foliage_entry = document.find("foliage");
	if (scene && foliage_entry != document.end())
	{
		ResourceManager& resource_manager = external_resources ? *external_resources : scene->getResourceManager();
		if (!readFoliage(*scene, resource_manager, *foliage_entry, data_root_path) ||
			(cooked && (!scene->getFoliage() || !scene->getFoliage()->model)))
		{
			if (cooked) return nullptr;
			LOG_WARNING("Scene", "Scene file '{}' contains an invalid or unavailable foliage definition.", scene_file_path);
		}
	}
	return scene;
}


std::unique_ptr<Scene> SceneLoader::loadByGuid(asset::Guid guid, const std::string& data_root_path, platform::IInput* input)
{
	if (!guid.isValid()) return nullptr;
	return loadSceneFile({}, data_root_path, nullptr, input, {}, guid);
}


std::unique_ptr<Scene> loadModelBranch(const asset::AssetRegistry& registry, asset::Guid id, ResourceManager& resources)
{
	using Json = nlohmann::json;
	const auto* record = registry.find(id);
	if (!record || record->metadata.type != asset::EAssetType::kModel) return {};
	const auto product = asset::readModelAsset(registry.root() / record->relative_path);
	if (!product || product->id.guid != id) return {};
	Json data = Json::from_cbor(product->document, true, false);
	const auto library = data.find("library");
	const auto settings = data.find("settings");
	if (data.size() != 2 || library == data.end() || !library->is_object() || !library->empty() || settings == data.end()) return {};
	constexpr const char* kModelSections[] = { "transform_groups", "models", "point_lights", "area_lights" };
	if (settings->size() != std::size(kModelSections) || !getSceneFormatError(*settings).empty()) return {};
	const auto models = settings->find("models");
	if (models == settings->end() || models->empty()) return {};
	std::map<std::string, std::string> ids;
	size_t roots = 0;
	const auto valid_vector = [](const Json& entry, const char* field)
	{
		const auto values = entry.find(field);
		return values != entry.end() && values->is_array() && values->size() == 3 &&
			std::all_of(values->begin(), values->end(), [](const auto& value)
			{
				return value.is_number() && std::isfinite(value.template get<float>());
			});
	};
	for (const char* key : kModelSections)
	{
		const auto entries = settings->find(key);
		if (entries == settings->end() || !entries->is_array()) return {};
		for (Json& entry : *entries)
		{
			if (!entry.is_object() || !valid_vector(entry, "position")) return {};
			if (std::string_view(key) == "models" && (!entry.contains("mesh_id") ||
				!valid_vector(entry, "scale") || !valid_vector(entry, "rotation_euler_degrees"))) return {};
			if (!entry.contains("parent_id") && !entry.contains("owner_id"))
			{
				if (std::string_view(key) != "transform_groups" || ++roots > 1) return {};
			}
			if (!entry.contains("owner_id"))
			{
				const std::string original = readStringField(entry, "object_id");
				const auto fresh = asset::Guid::generate();
				if (original.empty() || !fresh || !ids.emplace(original, fresh->toString()).second) return {};
				entry["object_id"] = fresh->toString();
			}
			if (std::string_view(key) != "transform_groups")
			{
				const auto component = asset::Guid::generate();
				if (!component || !entry.contains("component_id")) return {};
				entry["component_id"] = component->toString();
			}
		}
	}
	if (roots != 1) return {};
	for (Json& entries : *settings)
	{
		for (Json& entry : entries)
		{
			for (const char* field : { "parent_id", "owner_id" })
			{
				if (!entry.contains(field)) continue;
				const auto replacement = ids.find(readStringField(entry, field));
				if (replacement == ids.end()) return {};
				entry[field] = replacement->second;
			}
		}
	}
	auto cooked = readCookedScene(registry, { product->id, Json::to_cbor(data) });
	if (!cooked) return {};
	auto branch = loadSceneFromJsonText(cooked->settings.dump(), cooked->settings, asset::assetPathText(registry.root()),
		&resources, nullptr, {}, &*cooked);
	if (!branch || branch->getStaticMeshActors().size() != models->size()) return {};
	for (const auto& group : branch->getGroups())
	{
		if (!group.parent_id.isValid() && (group.world.position != math::Vector3{} ||
			group.world.rotation != math::Quaternion{} || group.world.scale != math::Vector3{ 1, 1, 1 })) return {};
	}
	for (const auto& actor : branch->getStaticMeshActors()) actor->setSourceModelIndex(StaticMeshActor::kNoSourceModelIndex);
	return branch;
}


std::unique_ptr<Scene> SceneLoader::loadFromFile(const std::string& scene_name, const std::string& data_root_path,
	platform::IInput* input, const std::shared_ptr<const CpuAssetCache>& cache)
{
	return loadSceneFile(scene_name, data_root_path, nullptr, input, cache);
}


std::unique_ptr<Scene> SceneLoader::loadFromFile(const std::string& scene_name, ResourceManager& resource_manager,
	const std::string& data_root_path, platform::IInput* input)
{
	return loadSceneFile(scene_name, data_root_path, &resource_manager, input, {});
}


std::shared_ptr<StaticMeshActor> SceneLoader::createModelActor(ResourceManager& resource_manager, const std::string& model_path,
	const std::string& actor_name)
{
	const asset::LoadedModelData& loaded_model = resource_manager.getOrLoadModel(actor_name, model_path);
	if (loaded_model.primitives.empty())
	{
		return {};
	}

	SceneModelEntry entry;
	entry.use_gltf_node_transforms = true;
	return createActorFromLoadedModel(loaded_model, model_path, math::Transform::identity(), entry, actor_name);
}


ModelImportResult SceneLoader::addModel(Scene& scene, const std::string& model_path, const std::string& actor_name,
	EModelImportMode mode)
{
	ResourceManager& resource_manager = scene.getResourceManager();
	ModelImportResult result;
	result.actor = createModelActor(resource_manager, model_path, actor_name);
	if (!result.actor)
	{
		return result;
	}
	scene.addActor(result.actor);
	if (mode == EModelImportMode::kModelOnly)
	{
		return result;
	}

	const asset::LoadedModelData& loaded_model = resource_manager.getOrLoadModel(actor_name, model_path);
	if (!loaded_model.perspective_cameras.empty())
	{
		const asset::LoadedPerspectiveCamera& imported = loaded_model.perspective_cameras.front();
		Camera& camera = scene.getCamera();
		const float aspect = imported.aspect > 0.0f ? imported.aspect : camera.getAspect();
		const float far_plane = std::isfinite(imported.far_plane) && imported.far_plane > imported.near_plane
			? imported.far_plane : std::max(camera.getFarPlane(), imported.near_plane * 2.0f);
		camera.setLookAt(imported.position, imported.position + imported.forward, imported.up);
		camera.setPerspective(imported.fov_y, aspect, imported.near_plane, far_plane);
		scene.setHasCamera(true);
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
		light.enabled = !scene.hasDirectionalLight() || light.enabled;
		scene.setHasDirectionalLight(true);
		result.imported_directional_light = true;
	}

	return result;
}


std::shared_ptr<FoliageLayer> SceneLoader::createFoliageLayer(ResourceManager& resource_manager, const std::string& data_root_path,
	const std::string& asset_path, bool allow_unavailable_asset)
{
	const ResolvedDataAsset path = resolveDataAsset(data_root_path, asset_path);
	if (path.absolute.empty())
	{
		return nullptr;
	}
	const std::string model_path = utility::translateWStringToString(path.absolute.generic_wstring());
	const std::string model_name = utility::translateWStringToString(path.relative.stem().wstring());
	std::shared_ptr<FoliageLayer> layer = std::make_shared<FoliageLayer>();
	layer->model_path = utility::translateWStringToString(path.relative.generic_wstring());
	const asset::LoadedModelData& loaded_model = resource_manager.getOrLoadModel(model_name, model_path);
	if (loaded_model.primitives.empty())
	{
		return allow_unavailable_asset ? layer : nullptr;
	}
	for (const asset::LoadedPrimitiveData& primitive : loaded_model.primitives)
	{
		if (primitive.material_index < 0 || static_cast<size_t>(primitive.material_index) >= loaded_model.materials.size() ||
			loaded_model.materials[primitive.material_index].alpha_mode != asset::EAlphaMode::kBlend)
		{
			continue;
		}
		if (loaded_model.mesh_instances.empty() || std::any_of(loaded_model.mesh_instances.begin(), loaded_model.mesh_instances.end(),
			[&primitive](const asset::LoadedMeshInstance& instance) { return instance.mesh_index == primitive.mesh_index; }))
		{
			LOG_WARNING("Scene", "Foliage model '{}' requires opaque or alpha-masked materials.", model_path);
			return allow_unavailable_asset ? layer : nullptr;
		}
	}
	SceneModelEntry entry;
	entry.use_gltf_node_transforms = true;
	layer->model = createActorFromLoadedModel(loaded_model, model_path, math::Transform::identity(), entry, model_name);
	return layer;
}


void SceneLoader::populateSceneActorsFromGltf(Scene& scene, const std::string& gltf_file_path)
{
	populateSceneActorsFromGltf(scene, gltf_file_path, scene.getResourceManager());
}


void SceneLoader::populateSceneActorsFromGltf(Scene& scene, const std::string& gltf_file_path, ResourceManager& resource_manager)
{
	const asset::LoadedModelData& loaded_model = resource_manager.getOrLoadModel(gltf_file_path, gltf_file_path);
	scene.addActor(createActorFromLoadedModel(loaded_model, gltf_file_path, math::Transform::identity(), SceneModelEntry{}));
}

}  // namespace scene
