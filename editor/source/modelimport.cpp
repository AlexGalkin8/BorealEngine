#include "modelimport.hpp"
#include "levelstorage.h"
#include "../../engine/deploy/materialcooker.hpp"

#include <engine/asset/meshasset.h>
#include <engine/asset/sceneasset.h>
#include <engine/scene/sceneproducts.h>
#include <assimp/Importer.hpp>
#include <assimp/postprocess.h>
#include <assimp/scene.h>
#include <json.hpp>

#include <algorithm>
#include <cmath>
#include <format>


namespace editor {
namespace {

namespace fs = std::filesystem;
using Json = nlohmann::json;
using Vector = math::Vector3;

Json xyz(const Vector& v)
{
	return { v.x, v.y, v.z };
}

std::string guid()
{
	return asset::Guid::generate().value().toString();
}

struct StagingFolder
{
	fs::path path;
	~StagingFolder()
	{
		std::error_code ignored;
		if (!path.empty()) fs::remove_all(path, ignored);
	}
};

bool appendLights(const fs::path& source, Json& lights, const std::string& root, float scale, Vector pivot)
{
	Assimp::Importer reader;
	const auto* scene = reader.ReadFile(asset::assetPathText(source), aiProcess_MakeLeftHanded);
	if (!scene || !scene->mRootNode) return false;
	for (unsigned i = 0; i < scene->mNumLights; ++i)
	{
		const auto& light = *scene->mLights[i];
		if (light.mType != aiLightSource_POINT) continue;
		auto p = light.mPosition;
		for (auto* node = scene->mRootNode->FindNode(light.mName); node; node = node->mParent) p = node->mTransformation * p;
		const auto c = light.mColorDiffuse;
		const auto intensity = std::max({ c.r, c.g, c.b, 0.001f });
		lights.push_back({ { "object_id", guid() }, { "component_id", guid() }, { "parent_id", root },
			{ "position", xyz(Vector(p.x, p.y, p.z) * scale - pivot) }, { "intensity", intensity },
			{ "color", { c.r / intensity, c.g / intensity, c.b / intensity } }, { "radius", 3.f }, { "enabled", true } });
	}
	return true;
}

}  // namespace


bool importModel(const fs::path& source, const fs::path& destination, const ModelImportOptions& options, std::string& error)
try
{
	error = "Choose a new folder name. Existing assets are preserved.";
	if (!std::isfinite(options.scale) || options.scale <= 0 || fs::exists(destination) || !fs::is_directory(destination.parent_path())) return false;
	const auto staging = destination.parent_path() / asset::assetPath(".import-" + guid());
	if (!fs::create_directory(staging)) return false;
	StagingFolder cleanup{ staging };
	error = "The source has no usable triangle meshes.";
	auto model = asset::AssetManager::importModel(asset::assetPathText(source), true);
	if (model.primitives.empty() || model.mesh_instances.empty()) return false;
	std::set<std::string> names;
	for (auto& material : model.materials)
	{
		if (material.name.empty()) material.name = "Material";
		while (!names.insert(material.name).second) material.name += "_";
	}
	for (size_t i = 0; i < model.nodes.size(); ++i)
		if (model.nodes[i].name.empty()) model.nodes[i].name = "Part " + std::to_string(i + 1);
	const auto id = asset::Guid::generate().value();
	auto imported = asset::AssetManager::splitModel({ id }, std::move(model));
	const auto products = asset::indexModelProducts(imported.model);
	const auto& data = *imported.model.data;
	if (products.meshes.empty() || products.meshes.size() != data.primitives.size()) return false;
	constexpr auto policy = asset::ECompressionPolicy::kBalanced;
	std::map<int32_t, uint32_t> materials;
	if (options.materials && !data.materials.empty())
	{
		error = "Cannot prepare materials. Check referenced image files.";
		if (!cookMaterials(source, staging, policy, imported, products, true)) return false;
		for (const auto& [key, material] : products.materials)
			materials[material->material_index] = key.sub_id;
	}
	const auto root = guid();
	Json actors = Json::array();
	Json lights = Json::array();
	math::AABB bounds;
	error = "Cannot prepare mesh data or LODs.";
	for (const auto& [key, mesh] : products.meshes)
	{
		asset::MeshLods lods;
		if (asset::canPrepareMeshLods(data, *mesh.data) && !asset::prepareMeshLods(mesh->mesh_data, lods)) return false;
		if (!asset::writeMeshAsset(staging / std::format("Mesh_{:03}.bmesh", mesh->mesh_index + 1), key, *mesh.data, policy, &lods)) return false;
		for (const auto& item : data.mesh_instances)
		{
			if (item.mesh_index != mesh->mesh_index) continue;
			auto m = item.transform;
			for (const auto& vertex : mesh->mesh_data.vertices)
			{
				const auto& a = vertex.position;
				const auto p = m * math::Vector4(a[0], a[1], a[2], 1.f);
				bounds.expand(Vector(p.x, p.y, p.z) * options.scale);
			}
			const auto axis = [&](int i) { return Vector(m[0][i], m[1][i], m[2][i]); };
			Vector factors(axis(0).length(), axis(1).length(), axis(2).length());
			if (axis(0).cross(axis(1)).dot(axis(2)) < 0.f) factors.x *= -1.f;
			error = "Unsupported zero scale or shear. Apply transforms before importing.";
			for (int i = 0; i < 3; ++i)
			{
				if (std::abs(factors[i]) < 1e-7f) return false;
				for (int j = 0; j < 3; ++j) m[j][i] /= factors[i];
			}
			if (std::max({ std::abs(axis(0).dot(axis(1))), std::abs(axis(0).dot(axis(2))), std::abs(axis(1).dot(axis(2))) }) > 0.001f) return false;
			actors.push_back({ { "actor_name", data.nodes.at(item.node_index).name }, { "asset_id", id.toString() },
				{ "object_id", guid() }, { "component_id", guid() }, { "parent_id", root }, { "mesh_id", key.sub_id },
				{ "material_id", materials[mesh->material_index] }, { "mobility", "static" },
				{ "position", xyz(axis(3) * options.scale) }, { "scale", xyz(factors * options.scale) },
				{ "rotation_euler_degrees", xyz(translateRotationToEulerDegrees(m)) } });
		}
	}
	if (!bounds.isValid() || actors.empty()) return false;
	Vector pivot = options.pivot == 2 ? Vector{} : bounds.center();
	if (options.pivot == 0) pivot.y = bounds.min.y;
	for (auto& actor : actors)
	{
		for (int j = 0; j < 3; ++j) actor["position"][j] = actor["position"][j].get<float>() - pivot[j];
	}
	if (options.lights && !appendLights(source, lights, root, options.scale, pivot)) return false;
	const auto label = asset::assetPathText(destination.filename());
	Json group{ { "object_id", root }, { "name", label }, { "position", { 0., 0., 0. } },
		{ "rotation_xyzw", { 0., 0., 0., 1. } }, { "scale", 1. } };
	Json settings{ { "models", actors }, { "transform_groups", Json::array({ group }) },
		{ "point_lights", lights }, { "area_lights", Json::array() } };
	const auto bytes = Json::to_cbor(Json{ { "settings", settings }, { "library", Json::object() } });
	error = "Could not validate model dependencies.";
	const asset::AssetId model_id{ asset::Guid::generate().value() };
	asset::AssetRegistry registry;
	if (!asset::writeModelAsset(staging / asset::assetPath(label + ".bmodel"), model_id, bytes) ||
		!registry.scan(staging, asset::EScanMode::kReadOnly, false) ||
		!scene::resolveSceneProducts(registry, { model_id, bytes })) return false;
	fs::rename(staging, destination);
	cleanup.path.clear();
	error.clear();
	return true;
}
catch (const std::exception& exception)
{
	error = exception.what();
	return false;
}

}  // namespace editor
