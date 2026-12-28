#include <engine/asset/assetmanager.h>
#include <engine/asset/meshasset.h>
#include <engine/asset/materialasset.h>

#include <algorithm>
#include <span>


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
	std::map<std::string, std::vector<const LoadedPrimitiveData*>> grouped;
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
		grouped[key].push_back(&primitive);
	}
	for (const auto& [key, primitives] : grouped)
	{
		if (primitives.size() == 1)
		{
			add(result.meshes, *primitives.front(), key);
			continue;
		}
		// Repeated node/material names need a discriminator independent of import order.
		for (const auto* primitive : primitives)
		{
			uint64_t hash = 14695981039346656037ull;
			const auto append = [&](const auto& values)
			{
				for (const auto byte : std::as_bytes(std::span(values)))
				{
					hash = (hash ^ std::to_integer<uint8_t>(byte)) * 1099511628211ull;
				}
			};
			append(primitive->mesh_data.vertices);
			append(primitive->mesh_data.indices);
			add(result.meshes, *primitive, key + "/" + std::to_string(hash));
		}
	}
	// Unnamed material slots are identified by their sorted set of mesh owners.
	std::map<uint32_t, std::string> unnamed;
	for (const auto& [id, mesh] : result.meshes)
	{
		const int32_t slot = mesh->material_index;
		if (slot >= 0 && static_cast<size_t>(slot) < model->materials.size() && model->materials[slot].name.empty())
		{
			unnamed[slot] += "/" + std::to_string(id.sub_id);
		}
	}
	for (const auto& [slot, owners_key] : unnamed)
	{
		add(result.materials, model->materials[slot], "unnamed-material" + owners_key);
	}
	return result;
}


AssetHandle<LoadedPrimitiveData> AssetManager::loadMesh(AssetId id)
{
	const auto& meshes = registry_.meshProducts();
	if (const auto it = meshes.find(id); it != meshes.end())
	{
		auto& weak = meshes_[id];
		if (auto mesh = weak.lock())
		{
			return { id, mesh };
		}
		auto primitive = readMeshAsset(registry_.root() / it->second, id);
		if (!primitive)
		{
			return {};
		}
		auto mesh = std::make_shared<LoadedPrimitiveData>(std::move(*primitive));
		weak = mesh;
		return { id, mesh };
	}
	const auto products = indexModelProducts(loadModel({ id.guid }));
	const auto found = products.meshes.find(id);
	return found == products.meshes.end() ? AssetHandle<LoadedPrimitiveData>{} : found->second;
}


AssetHandle<ResolvedMaterial> AssetManager::loadMaterialWithTextures(AssetId id)
{
	const auto& materials = registry_.materialProducts();
	const auto it = materials.find(id);
	if (it == materials.end())
	{
		return {};
	}
	auto& weak = materials_[id];
	if (auto material = weak.lock())
	{
		return { id, material };
	}
	auto product = readMaterialAsset(registry_.root() / it->second);
	if (!product || product->id != id)
	{
		return {};
	}
	auto result = std::make_shared<ResolvedMaterial>();
	result->parameters = std::move(product->parameters);
	auto& textures = result->textures;
	for (size_t i = 0; i < product->textures.size(); ++i)
	{
		const auto reference = product->textures[i];
		if (!reference.isValid())
		{
			continue;
		}
		auto texture = loadTexture(reference);
		const auto slot = kMaterialSlots[i];
		if (!texture || (slot.srgb ? texture->srgb_mips : texture->linear_mips).pixels.empty())
		{
			return {};
		}
		const auto found = std::ranges::find(textures, reference, &AssetHandle<LoadedTextureData>::id);
		result->parameters.*slot.index = static_cast<int32_t>(found - textures.begin());
		if (found == textures.end())
		{
			textures.push_back(std::move(texture));
		}
	}
	weak = result;
	return { id, result };
}


AssetHandle<LoadedMaterialData> AssetManager::loadMaterial(AssetId id)
{
	if (registry_.materialProducts().contains(id))
	{
		const auto material = loadMaterialWithTextures(id);
		if (!material) return {};
		return { id, std::shared_ptr<const LoadedMaterialData>(material.data, &material->parameters) };
	}
	const auto products = indexModelProducts(loadModel({ id.guid }));
	const auto found = products.materials.find(id);
	return found == products.materials.end() ? AssetHandle<LoadedMaterialData>{} : found->second;
}

}  // namespace asset
