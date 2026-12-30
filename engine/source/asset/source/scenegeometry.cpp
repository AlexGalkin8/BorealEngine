#include <engine/asset/scenegeometry.h>
#include <engine/asset/materialasset.h>
#include <engine/asset/meshasset.h>
#include <engine/asset/sceneasset.h>
#include <engine/asset/textureasset.h>
#include <engine/core/utility/log.h>

#include "../../../third_party/tinygltf/source/json.hpp"

#include <charconv>
#include <cmath>


namespace asset {

namespace {

using Json = nlohmann::json;


bool readMatrix(const Json& data, math::Matrix4x4& matrix)
{
	if (!data.is_array() || data.size() != 16) return false;
	for (uint32_t i = 0; i < 16; ++i)
	{
		if (!data[i].is_number()) return false;
		const float value = data[i].get<float>();
		if (!std::isfinite(value)) return false;
		matrix[i / 4][i % 4] = value;
	}
	return true;
}


std::optional<LoadedPrimitiveData> readMeshProduct(const AssetRegistry& registry, AssetId id, ProductFiles* files)
{
	const auto product = registry.meshProducts().find(id);
	if (product == registry.meshProducts().end())
	{
		LOG_ERROR("Assets", "Missing mesh {} / {}.", id.guid.toString(), id.sub_id);
		return {};
	}
	auto mesh = readMeshAsset(registry.root() / product->second, id);
	if (!mesh)
	{
		LOG_ERROR("Assets", "Invalid mesh '{}'.", assetPathText(product->second));
		return {};
	}
	if (files) files->insert(product->second);
	return mesh;
}


bool readMaterials(const AssetRegistry& registry, Guid guid, const Json& materials, LoadedModelData& model,
	ProductFiles* files, bool standalone = false)
{
	if (!materials.is_array()) return false;
	std::map<AssetId, int32_t> indices;
	for (const auto& slot : materials)
	{
		AssetId id{ guid };
		if (!readProductIndex(slot, id.sub_id)) return false;
		if (!id.sub_id)
		{
			// Assimp can append an unnamed, unused default material.
			model.materials.emplace_back();
			continue;
		}
		const auto product = registry.materialProducts().find(id);
		if (product == registry.materialProducts().end())
		{
			LOG_ERROR("Assets", "Missing material {} / {}.", id.guid.toString(), id.sub_id);
			return false;
		}
		if (files) files->insert(product->second);
		auto material = readMaterialAsset(registry.root() / product->second);
		if (!material || material->id != id)
		{
			LOG_ERROR("Assets", "Invalid material '{}'.", assetPathText(product->second));
			return false;
		}
		if (standalone) material->parameters.material_index = static_cast<uint32_t>(model.materials.size());
		else if (material->parameters.material_index != model.materials.size()) return false;
		for (size_t i = 0; i < material->textures.size(); ++i)
		{
			const auto texture_id = material->textures[i];
			if (!texture_id.isValid()) continue;
			const auto [it, inserted] = indices.emplace(texture_id, static_cast<int32_t>(model.textures.size()));
			if (inserted)
			{
				std::filesystem::path relative;
				if (texture_id.sub_id)
				{
					const auto texture = registry.textureProducts().find(texture_id);
					if (texture != registry.textureProducts().end()) relative = texture->second;
				}
				else
				{
					const auto* record = registry.find(texture_id.guid);
					if (record && isCookedTexture(record->relative_path)) relative = record->relative_path;
				}
				if (relative.empty())
				{
					LOG_ERROR("Assets", "Material '{}' requires missing texture {} / {}.",
						assetPathText(product->second), texture_id.guid.toString(), texture_id.sub_id);
					return false;
				}
				if (files) files->insert(relative);
				auto texture = readTextureAsset(registry.root() / relative, texture_id);
				if (!texture)
				{
					LOG_ERROR("Assets", "Material '{}' references invalid texture '{}'.", assetPathText(product->second), assetPathText(relative));
					return false;
				}
				texture->texture_index = static_cast<uint32_t>(it->second);
				model.textures.push_back(std::move(*texture));
			}
			const auto& texture = model.textures[it->second];
			const auto binding = kMaterialSlots[i];
			if ((binding.srgb ? texture.srgb_mips : texture.linear_mips).pixels.empty())
			{
				LOG_ERROR("Assets", "Material '{}' requires {} mips for texture {} / {}.", assetPathText(product->second),
					binding.srgb ? "sRGB" : "linear", texture_id.guid.toString(), texture_id.sub_id);
				return false;
			}
			material->parameters.*binding.index = it->second;
		}
		model.materials.push_back(std::move(material->parameters));
	}
	return true;
}


bool readModel(const AssetRegistry& registry, Guid guid, const Json& data, LoadedModelData& model, ProductFiles* files,
	bool geometry_only)
{
	if (!data.contains("materials") || !data.contains("meshes") || !data.contains("nodes") || !data.contains("instances") ||
		!data.contains("use_nodes") || !data.at("use_nodes").is_boolean()) return false;
	const auto& materials = data.at("materials");
	const auto& meshes = data.at("meshes");
	const auto& nodes = data.at("nodes");
	const auto& instances = data.at("instances");
	if (!meshes.is_array() || meshes.empty() || !nodes.is_array() || !instances.is_array() ||
		!materials.is_array() || (!geometry_only && !readMaterials(registry, guid, materials, model, files))) return false;

	std::set<uint32_t> mesh_indices;
	std::set<std::pair<uint32_t, uint32_t>> primitives;
	for (const auto& sub : meshes)
	{
		AssetId id{ guid };
		if (!readProductIndex(sub, id.sub_id)) return false;
		auto mesh = readMeshProduct(registry, id, files);
		if (!mesh || !primitives.emplace(mesh->mesh_index, mesh->primitive_index).second) return false;
		if (mesh->material_index >= 0)
		{
			const size_t index = static_cast<size_t>(mesh->material_index);
			uint32_t slot = 0;
			if (index >= materials.size() || !readProductIndex(materials[index], slot) || !slot) return false;
		}
		mesh_indices.insert(mesh->mesh_index);
		model.primitives.push_back(std::move(*mesh));
	}
	model.use_node_transforms_by_default = data.at("use_nodes").get<bool>();
	model.nodes.resize(nodes.size());
	for (size_t i = 0; i < nodes.size(); ++i)
	{
		const auto& record = nodes.at(i);
		auto& node = model.nodes[i];
		if (!record.is_array() || record.size() < 4 || !record[0].is_string() || !record[2].is_array() ||
			!readProductIndex(record[1], node.parent_index)) return false;
		node.name = record[0].get<std::string>();
		if (node.parent_index != ModelNode::kNoParent)
		{
			if (node.parent_index >= i) return false;
			model.nodes[node.parent_index].children.push_back(static_cast<uint32_t>(i));
		}
		node.mesh_indices.reserve(record[2].size());
		for (const Json& index : record[2])
		{
			uint32_t mesh = 0;
			if (!readProductIndex(index, mesh) || !mesh_indices.contains(mesh)) return false;
			node.mesh_indices.push_back(mesh);
		}
		if (!readMatrix(record.at(3), node.local_transform)) return false;
	}
	for (const auto& record : instances)
	{
		auto& instance = model.mesh_instances.emplace_back();
		if (!record.is_array() || record.size() < 3 || !readProductIndex(record[0], instance.mesh_index) ||
			!readProductIndex(record[1], instance.node_index)) return false;
		if (instance.node_index >= nodes.size() || !mesh_indices.contains(instance.mesh_index) ||
			!readMatrix(record.at(2), instance.transform)) return false;
	}
	return true;
}

}  // namespace


static bool decode(const AssetRegistry& registry, const SceneHierarchy& product, LoadedModelData& model,
	ProductFiles* files, bool geometry_only)
{
	LoadedModelData decoded;
	const Json data = Json::from_cbor(product.document, true, false);
	if (!readModel(registry, product.guid, data, decoded, files, geometry_only)) return false;
	model = std::move(decoded);
	return true;
}


bool decodeHierarchyGeometry(const AssetRegistry& registry, const SceneHierarchy& product, LoadedModelData& model)
{
	return decode(registry, product, model, nullptr, true);
}


bool decodeSceneHierarchy(const AssetRegistry& registry, const SceneHierarchy& product, LoadedModelData& model, ProductFiles* files)
{
	return decode(registry, product, model, files, false);
}


bool loadMaterialAsset(const AssetRegistry& registry, AssetId id, LoadedModelData& model, ProductFiles* files)
{
	return id.sub_id && readMaterials(registry, id.guid, Json::array({ id.sub_id }), model, files, true);
}

std::string MeshReference::key() const
{
	return mesh.guid.toString() + "." + std::to_string(mesh.sub_id) + "." + std::to_string(material) + ".bmesh";
}


std::optional<MeshReference> MeshReference::parse(const std::filesystem::path& filename)
{
	const auto stem = filename.stem();
	const auto guid = Guid::parse(assetPathText(stem.stem().stem()));
	if (!guid || filename.extension() != ".bmesh") return {};
	MeshReference ref{ { *guid } };
	const auto number = [](const std::string& value, uint32_t& out)
	{
		if (value.size() < 2 || value.front() != '.') return false;
		const auto end = value.data() + value.size();
		const auto parsed = std::from_chars(value.data() + 1, end, out);
		return parsed.ec == std::errc{} && parsed.ptr == end;
	};
	if (!number(assetPathText(stem.stem().extension()), ref.mesh.sub_id) || !ref.mesh.sub_id ||
		!number(assetPathText(stem.extension()), ref.material)) return {};
	return ref;
}


bool loadSceneMeshes(const AssetRegistry& registry, std::span<const MeshReference> refs, LoadedModelData& model, ProductFiles* files)
{
	if (refs.empty()) return false;
	LoadedModelData result;
	const auto guid = refs.front().mesh.guid;
	Json materials = Json::array();
	std::map<uint32_t, int32_t> indices;
	for (const auto& ref : refs)
	{
		if (ref.mesh.guid != guid) return false;
		auto primitive = readMeshProduct(registry, ref.mesh, files);
		if (!primitive) return false;
		primitive->material_index = -1;
		if (ref.material)
		{
			const auto [slot, inserted] = indices.emplace(ref.material, static_cast<int32_t>(materials.size()));
			if (inserted) materials.push_back(ref.material);
			primitive->material_index = slot->second;
		}
		if (refs.size() > 1)
		{
			// Different material bindings of the same mesh need distinct render keys.
			primitive->mesh_index = static_cast<uint32_t>(result.primitives.size());
			primitive->primitive_index = 0;
		}
		result.primitives.push_back(std::move(*primitive));
	}
	if (!readMaterials(registry, guid, materials, result, files, true)) return false;
	model = std::move(result);
	return true;
}


bool loadSceneMesh(const AssetRegistry& registry, MeshReference ref, LoadedModelData& model, ProductFiles* files)
{
	return loadSceneMeshes(registry, std::span(&ref, 1), model, files);
}


std::optional<MeshReference> defaultMeshReference(const AssetRegistry& registry, AssetId mesh)
{
	const auto it = registry.meshProducts().find(mesh);
	if (it == registry.meshProducts().end()) return {};
	const auto info = inspectMeshAsset(registry.root() / it->second);
	if (!info || info->id != mesh) return {};
	MeshReference ref{ mesh };
	if (info->material_index < 0) return ref;
	for (const auto& [id, path] : registry.materialProducts())
	{
		if (id.guid != mesh.guid) continue;
		const auto material = readMaterialAsset(registry.root() / path);
		if (material && material->id == id && material->parameters.material_index == info->material_index)
		{
			ref.material = id.sub_id;
			break;
		}
	}
	return ref;
}

}  // namespace asset
