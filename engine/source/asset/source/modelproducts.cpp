#include <engine/asset/assetmanager.h>

#include <algorithm>


namespace asset {

ModelProducts indexModelProducts(const AssetHandle<LoadedModelData>& model)
{
	ModelProducts result;
	if (!model || !model.id.isValid() || model.id.sub_id)
	{
		return result;
	}

	std::map<AssetId, std::string> keys;
	const auto add = [&]<typename T>(std::map<AssetId, AssetHandle<T>>& products, const T& value, const std::string& key)
	{
		uint32_t hash = 2166136261u;
		for (unsigned char byte : key)
		{
			hash = (hash ^ byte) * 16777619u;
		}
		const AssetId id{ model.id.guid, hash };
		const auto [it, inserted] = keys.emplace(id, key);
		if (!hash || !inserted)
		{
			result.conflicts.push_back(it->second + " / " + key);
			result.meshes.erase(id);
			result.materials.erase(id);
			result.textures.erase(id);
			return;
		}
		products.emplace(id, AssetHandle<T>{ id, std::shared_ptr<const T>(model.data, &value) });
	};

	for (const auto& material : model->materials)
	{
		if (!material.name.empty())
		{
			add(result.materials, material, "material/" + material.name);
		}
	}
	for (const auto& texture : model->textures)
	{
		const auto& name = texture.name.empty() ? texture.uri : texture.name;
		if (!name.empty() && !name.starts_with("data:") && !name.starts_with("*"))
		{
			add(result.textures, texture, "texture/" + name);
		}
	}

	// A mesh can be instanced by multiple named nodes. Select a deterministic owner.
	std::map<uint32_t, std::string> owners;
	for (const auto& node : model->nodes)
	{
		if (node.name.empty())
		{
			continue;
		}
		for (uint32_t index : node.mesh_indices)
		{
			auto [owner, inserted] = owners.emplace(index, node.name);
			if (!inserted)
			{
				owner->second = std::min(owner->second, node.name);
			}
		}
	}
	for (const auto& primitive : model->primitives)
	{
		const auto owner = owners.find(primitive.mesh_index);
		if (owner == owners.end())
		{
			continue;
		}
		std::string key = "mesh/" + owner->second;
		if (primitive.material_index >= 0 && static_cast<size_t>(primitive.material_index) < model->materials.size())
		{
			key += "/" + model->materials[primitive.material_index].name;
		}
		add(result.meshes, primitive, key);
	}
	return result;
}


AssetHandle<LoadedPrimitiveData> AssetManager::loadMesh(AssetId id)
{
	const auto products = indexModelProducts(loadModel({ id.guid }));
	const auto found = products.meshes.find(id);
	return found == products.meshes.end() ? AssetHandle<LoadedPrimitiveData>{} : found->second;
}


AssetHandle<LoadedMaterialData> AssetManager::loadMaterial(AssetId id)
{
	const auto products = indexModelProducts(loadModel({ id.guid }));
	const auto found = products.materials.find(id);
	return found == products.materials.end() ? AssetHandle<LoadedMaterialData>{} : found->second;
}

}  // namespace asset
