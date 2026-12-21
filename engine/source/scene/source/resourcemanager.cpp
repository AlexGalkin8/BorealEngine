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

class ResourceManager::Impl
{
public:
	void setCpuAssetCache(std::weak_ptr<const CpuAssetCache> cache) { cache_ = std::move(cache); }
	uint64_t getGeometryRevision() const { return geometry_revision_; }
	const std::filesystem::path& getPackagedTextureRoot() const { return packaged_texture_root_; }
	void setPackagedTextureRoot(std::filesystem::path root) { packaged_texture_root_ = std::move(root); }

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

		if (const auto cache = cache_.lock())
		{
			const auto cached = cache->models.find(model_path);
			if (cached != cache->models.end())
			{
				LOG_INFO("Scene", "CPU asset cache hit '{}'.", model_path);
				return storeModel(model_path, cached->second, nullptr);
			}
		}
		return storeModel(model_path, asset::loadModel(model_path, true));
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

	ModelUploads takePendingModelUploads(const std::function<bool(const std::string&)>& has_gpu_model)
	{
		ModelUploads uploads;
		uploads.reserve(pending_models_.size());
		const std::filesystem::path mesh_lod_root = getMeshLodRoot();
		for (auto* pending : pending_models_)
		{
			auto& [path, model] = *pending;
			if (has_gpu_model(path))
			{
				if (model.pending)
				{
					model.pending->textures = {};
					model.pending.reset();
				}
				model.mesh_lods = {};
				continue;
			}
			prepareModelMeshLods(model, [&mesh_lod_root](const asset::LoadedMeshData& mesh, asset::MeshLods& lods)
			{
				asset::prepareMeshLods(mesh, lods, mesh_lod_root);
			});
			// A cache snapshot normally pins the GPU entry. A different renderer still needs its own texture payload.
			auto textures = model.pending ? std::move(model.pending->textures) : asset::loadModel(path, true).textures;
			model.pending.reset();
			uploads.emplace(path, ModelUpload{ model.data, std::move(textures), std::move(model.mesh_lods) });
		}
		pending_models_.clear();
		return uploads;
	}

	core::JobHandle scheduleAssetPreparation(core::JobManager& jobs, const std::function<bool(const std::string&)>& has_gpu_model)
	{
		std::vector<core::JobHandle> preparation;
		const std::filesystem::path mesh_lod_root = getMeshLodRoot();
#ifndef BOREAL_DEPLOY
		const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
#endif
		for (auto* pending : pending_models_)
		{
			auto& [path, imported] = *pending;
			if (has_gpu_model(path) || !imported.pending)
			{
				continue;
			}
			asset::LoadedModelData& model = *imported.pending;
			prepareModelMeshLods(imported, [&](const asset::LoadedMeshData& mesh, asset::MeshLods& lods)
			{
				preparation.push_back(jobs.schedule("Prepare mesh LODs", [&mesh, &lods, mesh_lod_root]()
				{
					asset::prepareMeshLods(mesh, lods, mesh_lod_root);
				}));
			});
			const std::vector<asset::MaterialTextureUsage> usage = asset::getMaterialTextureUsage(model.materials, model.textures.size());
			for (size_t index = 0; index < usage.size(); ++index)
			{
				asset::LoadedTextureData& texture = model.textures[index];
				if ((usage[index].srgb || usage[index].usesLinear()) && (!texture.pixel_data.empty() || !texture.encoded_data.empty()))
				{
					preparation.push_back(jobs.schedule("Prepare material texture", [this, &texture, texture_usage = usage[index]]()
					{
						asset::prepareMaterialTexture(texture, texture_usage, packaged_texture_root_);
					}));
				}
			}
		}
		if (preparation.empty())
		{
			return {};
		}

#ifndef BOREAL_DEPLOY
		return jobs.schedule("Finish model asset preparation", [start, count = preparation.size()]()
		{
			const double milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
			LOG_INFO("Scene", "Finished {} texture and mesh preparation jobs in {:.2f} ms.", count, milliseconds);
		}, preparation);
#else
		return jobs.schedule("Finish model asset preparation", []() {}, preparation);
#endif
	}

private:
	struct ImportedModel
	{
		std::shared_ptr<const asset::LoadedModelData> data;
		// Only a fresh import owns mutable upload data. A cache hit never mutates shared geometry.
		std::shared_ptr<asset::LoadedModelData> pending;
		std::unordered_map<uint64_t, const asset::LoadedMeshData*> opaque_meshes;
		std::vector<asset::MeshLods> mesh_lods;
	};

	using ImportedModels = std::unordered_map<std::string, ImportedModel>;

private:
	std::filesystem::path getMeshLodRoot() const
	{
		return packaged_texture_root_.empty()
			? std::filesystem::path{} : packaged_texture_root_.parent_path() / asset::kPackagedMeshLodDirectory;
	}

	template<class Prepare>
	static void prepareModelMeshLods(ImportedModel& imported, Prepare prepare)
	{
		if (!imported.mesh_lods.empty())
		{
			return;
		}
		const asset::LoadedModelData& model = *imported.data;
		for (size_t index = 0; index < model.primitives.size(); ++index)
		{
			const asset::LoadedPrimitiveData& primitive = model.primitives[index];
			if (asset::canPrepareMeshLods(model, primitive))
			{
				if (imported.mesh_lods.empty())
				{
					imported.mesh_lods.resize(model.primitives.size());
				}
				prepare(primitive.mesh_data, imported.mesh_lods[index]);
			}
		}
	}


	const asset::LoadedModelData& storeModel(const std::string& path, asset::LoadedModelData model)
	{
		auto data = std::make_shared<asset::LoadedModelData>(std::move(model));
		return storeModel(path, data, data);
	}


	const asset::LoadedModelData& storeModel(const std::string& path, std::shared_ptr<const asset::LoadedModelData> data,
		std::shared_ptr<asset::LoadedModelData> pending)
	{
		ImportedModel imported{ std::move(data), std::move(pending), {}, {} };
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
	std::weak_ptr<const CpuAssetCache> cache_;
	ImportedModels models_by_path_;
	std::filesystem::path packaged_texture_root_;
	uint64_t geometry_revision_ = 0;
	// The cache does not erase imported models. Map entries stay valid across rehashes.
	std::vector<ImportedModels::value_type*> pending_models_;
};

std::unique_ptr<ResourceManager> ResourceManager::create()
{
	return std::unique_ptr<ResourceManager>(new ResourceManager());
}

uint64_t ResourceManager::getGeometryRevision() const
{
	return impl_->getGeometryRevision();
}


const std::filesystem::path& ResourceManager::getPackagedTextureRoot() const
{
	return impl_->getPackagedTextureRoot();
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


void ResourceManager::setCpuAssetCache(std::weak_ptr<const CpuAssetCache> cache)
{
	impl_->setCpuAssetCache(std::move(cache));
}


void ResourceManager::setPackagedTextureRoot(std::filesystem::path root)
{
	impl_->setPackagedTextureRoot(std::move(root));
}


ResourceManager::ModelUploads ResourceManager::takePendingModelUploads(const std::function<bool(const std::string&)>& has_gpu_model) const
{
	return impl_->takePendingModelUploads(has_gpu_model);
}


core::JobHandle ResourceManager::scheduleAssetPreparation(core::JobManager& jobs, const std::function<bool(const std::string&)>& has_gpu_model)
{
	return impl_->scheduleAssetPreparation(jobs, has_gpu_model);
}


ResourceManager::ResourceManager()
	: impl_(std::make_unique<Impl>())
{
}

ResourceManager::~ResourceManager() = default;

} // namespace scene
