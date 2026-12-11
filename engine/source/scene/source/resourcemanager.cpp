#include <engine/scene/resourcemanager.h>

#include <engine/core/asset/gltfloader.h>
#include <engine/core/asset/texturemips.h>
#include <engine/core/utility/log.h>
#include <engine/scene/actor.h>

#include <chrono>
#include <utility>


namespace scene {

static uint64_t makePrimitiveKey(uint32_t mesh_index, uint32_t primitive_index)
{
	return (static_cast<uint64_t>(mesh_index) << 32) | primitive_index;
}

static void prepareTexture(asset::LoadedTextureData& texture, asset::MaterialTextureUsage usage)
{
	asset::TexturePixels pixels = asset::packTexturePixels(texture);
	if (pixels.empty())
	{
		return;
	}

	if (usage.srgb && usage.linear)
	{
		texture.srgb_mips = pixels;
	}
	else if (usage.srgb)
	{
		texture.srgb_mips = std::move(pixels);
	}
	if (usage.linear)
	{
		texture.linear_mips = std::move(pixels);
	}
	asset::TexturePixels{}.swap(texture.pixel_data);

	const uint32_t width = static_cast<uint32_t>(texture.width);
	const uint32_t height = static_cast<uint32_t>(texture.height);
	if (usage.srgb)
	{
		asset::appendTextureMips(texture.srgb_mips, width, height, true);
	}
	if (usage.linear)
	{
		asset::appendTextureMips(texture.linear_mips, width, height, false);
	}
}


class ResourceManager::Impl
{
public:
	uint64_t getGeometryRevision() const { return geometry_revision_; }

	const asset::LoadedMeshData* findOpaqueMesh(const MeshHandle& mesh) const
	{
		const auto model = models_by_path_.find(mesh.resource_path);
		if (model == models_by_path_.end())
		{
			return nullptr;
		}
		const auto& opaque_meshes = model->second.opaque_meshes;
		const auto primitive = opaque_meshes.find(makePrimitiveKey(mesh.mesh_index, mesh.primitive_index));
		return primitive != opaque_meshes.end() ? primitive->second : nullptr;
	}

	const asset::LoadedModelData& getOrLoadModel(const std::string& model_name, const std::string& model_path)
	{
		(void)model_name;
		const auto model = models_by_path_.find(model_path);
		if (model != models_by_path_.end())
		{
			return *model->second.data;
		}

		return storeModel(model_path, asset::loadModel(model_path));
	}

	bool loadTerrainMaterial(const std::string& material_path)
	{
		const std::string key = terrainMaterialResourceKey(material_path);
		if (models_by_path_.contains(key))
		{
			return true;
		}

		asset::LoadedModelData material_file = asset::loadMaterialsFromGltf(material_path);
		if (material_file.materials.empty())
		{
			return false;
		}
		const asset::LoadedMaterialData& material = material_file.materials.front();
		const auto has_texture = [&material_file](int32_t texture_index)
		{
			return texture_index < 0 || (static_cast<size_t>(texture_index) < material_file.textures.size() &&
				!material_file.textures[texture_index].pixel_data.empty());
		};
		if (material.alpha_mode != asset::EAlphaMode::kOpaque || material.unlit || material.uses_specular_glossiness ||
			!has_texture(material.base_color_texture_index) || !has_texture(material.normal_texture_index) ||
			!has_texture(material.metallic_roughness_texture_index) || !has_texture(material.occlusion_texture_index) ||
			!has_texture(material.emissive_texture_index))
		{
			return false;
		}
		material_file.materials.resize(1);
		storeModel(key, std::move(material_file));
		return true;
	}

	ModelUploads takePendingModelUploads()
	{
		ModelUploads uploads;
		uploads.reserve(pending_models_.size());
		for (const auto* pending : pending_models_)
		{
			const auto& [path, model] = *pending;
			uploads.emplace(path, ModelUpload{ model.data, std::move(model.data->textures) });
		}
		pending_models_.clear();
		return uploads;
	}

	core::JobHandle scheduleTexturePreparation(core::JobManager& jobs, const std::function<bool(const std::string&)>& has_gpu_model)
	{
		std::vector<core::JobHandle> preparation;
#ifndef BOREAL_DEPLOY
		const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
#endif
		for (const auto* pending : pending_models_)
		{
			const auto& [path, imported] = *pending;
			if (has_gpu_model(path))
			{
				continue;
			}
			asset::LoadedModelData& model = *imported.data;
			const std::vector<asset::MaterialTextureUsage> usage = asset::getMaterialTextureUsage(model.materials, model.textures.size());
			for (size_t index = 0; index < usage.size(); ++index)
			{
				if ((usage[index].srgb || usage[index].linear) && !model.textures[index].pixel_data.empty())
				{
					preparation.push_back(jobs.schedule("Prepare material texture", [&texture = model.textures[index], format = usage[index]]()
					{
						prepareTexture(texture, format);
					}));
				}
			}
		}
		if (preparation.empty())
		{
			return {};
		}

#ifndef BOREAL_DEPLOY
		return jobs.schedule("Finish material texture preparation", [start, count = preparation.size()]()
		{
			const double milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
			LOG_INFO("Scene", "Prepared {} material textures in {:.2f} ms.", count, milliseconds);
		}, preparation);
#else
		return jobs.schedule("Finish material texture preparation", []() {}, preparation);
#endif
	}

private:
	struct ImportedModel
	{
		std::shared_ptr<asset::LoadedModelData> data;
		std::unordered_map<uint64_t, const asset::LoadedMeshData*> opaque_meshes;
	};

	using ImportedModels = std::unordered_map<std::string, ImportedModel>;

private:
	const asset::LoadedModelData& storeModel(const std::string& path, asset::LoadedModelData model)
	{
		ImportedModel imported{ std::make_shared<asset::LoadedModelData>(std::move(model)), {} };
		for (const asset::LoadedPrimitiveData& primitive : imported.data->primitives)
		{
			const int32_t material = primitive.material_index;
			const auto& materials = imported.data->materials;
			const bool opaque = material < 0 || static_cast<size_t>(material) >= materials.size() ||
				materials[material].alpha_mode == asset::EAlphaMode::kOpaque;
			if (opaque && !primitive.mesh_data.vertices.empty() && primitive.mesh_data.indices.size() >= 3)
			{
				const uint64_t key = makePrimitiveKey(primitive.mesh_index, primitive.primitive_index);
				imported.opaque_meshes.emplace(key, &primitive.mesh_data);
			}
		}
		const auto entry = models_by_path_.emplace(path, std::move(imported)).first;
		if (!entry->second.opaque_meshes.empty())
		{
			++geometry_revision_;
		}
		pending_models_.push_back(&*entry);
		return *entry->second.data;
	}

private:
	ImportedModels models_by_path_;
	uint64_t geometry_revision_ = 0;
	// The cache does not erase imported models. Map entries stay valid across rehashes.
	std::vector<const ImportedModels::value_type*> pending_models_;
};

std::unique_ptr<ResourceManager> ResourceManager::create()
{
	return std::unique_ptr<ResourceManager>(new ResourceManager());
}

uint64_t ResourceManager::getGeometryRevision() const
{
	return impl_->getGeometryRevision();
}


const asset::LoadedMeshData* ResourceManager::findOpaqueMesh(const MeshHandle& mesh) const
{
	return impl_->findOpaqueMesh(mesh);
}

const asset::LoadedModelData& ResourceManager::getOrLoadModel(const std::string& model_name, const std::string& model_path)
{
	return impl_->getOrLoadModel(model_name, model_path);
}


void ResourceManager::prepareActorModels(const StaticMeshActor& actor) const
{
	for (const MeshSlot& slot : actor.getMeshRenderer().getMeshSlots())
	{
		if (slot.mesh.hasResourcePath())
		{
			impl_->getOrLoadModel(actor.getName(), slot.mesh.resource_path);
		}
	}
}

bool ResourceManager::loadTerrainMaterial(const std::string& material_path)
{
	return impl_->loadTerrainMaterial(material_path);
}


std::string ResourceManager::terrainMaterialResourceKey(const std::string& material_path)
{
	return "terrain material:" + material_path;
}


ResourceManager::ModelUploads ResourceManager::takePendingModelUploads() const
{
	return impl_->takePendingModelUploads();
}


core::JobHandle ResourceManager::scheduleTexturePreparation(core::JobManager& jobs, const std::function<bool(const std::string&)>& has_gpu_model)
{
	return impl_->scheduleTexturePreparation(jobs, has_gpu_model);
}


ResourceManager::ResourceManager()
	: impl_(std::make_unique<Impl>())
{
}

ResourceManager::~ResourceManager() = default;

} // namespace scene
