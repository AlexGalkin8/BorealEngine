#include <engine/scene/resourcemanager.h>

#include <engine/asset/assetmanager.h>
#include <engine/core/asset/texturemips.h>
#include <engine/core/utility/log.h>
#include <engine/scene/actor.h>
#include <engine/scene/sceneproducts.h>

#include <charconv>
#include <chrono>
#include <utility>


namespace scene {

bool isTerrainMaterialSupported(const asset::LoadedMaterialData& material)
{
	return material.alpha_mode == asset::EAlphaMode::kOpaque && !material.unlit && !material.uses_specular_glossiness;
}


std::string terrainMaterialProductPath(asset::AssetId id)
{
	return "cooked/" + id.guid.toString() + "." + std::to_string(id.sub_id) + ".bmat";
}


asset::AssetId terrainMaterialProductId(const std::filesystem::path& path)
{
	if (path.parent_path().filename() != "cooked" || path.extension() != ".bmat") return {};
	const std::filesystem::path stem = path.stem();
	const auto guid = asset::Guid::parse(asset::assetPathText(stem.stem()));
	const std::string slot = asset::assetPathText(stem.extension());
	if (!guid || slot.size() < 2) return {};

	uint32_t sub_id = 0;
	const char* end = slot.data() + slot.size();
	const auto parsed = std::from_chars(slot.data() + 1, end, sub_id);
	if (parsed.ec != std::errc{} || parsed.ptr != end || !sub_id) return {};
	return { *guid, sub_id };
}


static uint64_t makePrimitiveKey(uint32_t mesh_index, uint32_t primitive_index)
{
	return (static_cast<uint64_t>(mesh_index) << 32) | primitive_index;
}

class ResourceManager::Impl : public std::enable_shared_from_this<ResourceManager::Impl>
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

	const asset::LoadedModelData& getOrLoadModel(const std::string& model_path, asset::AssetId id = {})
	{
		const auto model = models_by_path_.find(model_path);
		if (model != models_by_path_.end())
		{
			return *model->second.handle.data;
		}
		std::shared_ptr<const asset::LoadedModelData> shared;
		if (const auto cache = cache_.lock())
		{
			const auto cached = cache->models.find(model_path);
			if (cached != cache->models.end())
			{
				LOG_INFO("Scene", "CPU asset cache hit '{}'.", model_path);
				shared = cached->second;
			}
		}
		return storeModel(model_path, asset::AssetManager::prepareModel(id, model_path, std::move(shared)));
	}

	void registerCookedModel(const std::string& key, asset::AssetId id, asset::LoadedModelData model)
	{
		if (models_by_path_.contains(key)) return;
		// Keep one entry per primitive, including LOD0-only meshes, to skip runtime simplification.
		std::vector<asset::MeshLods> lods;
		lods.reserve(model.primitives.size());
		for (auto& primitive : model.primitives) lods.push_back(std::move(primitive.mesh_lods));
		storeModel(key, asset::AssetManager::splitModel(id, std::move(model)), std::move(lods));
	}

	bool loadTerrainMaterial(const std::string& material_path)
	{
		const std::string key = terrainMaterialResourceKey(material_path);
		const auto cached = models_by_path_.find(key);
		if (cached != models_by_path_.end())
		{
			const auto& materials = cached->second.handle.data->materials;
			return !materials.empty() && isTerrainMaterialSupported(materials.front());
		}

		if (material_path.ends_with(".bmat")) return false;
		asset::LoadedModelData material_file = asset::AssetManager::importMaterial(material_path);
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
		if (!isTerrainMaterialSupported(material) ||
			!has_texture(material.base_color_texture_index) || !has_texture(material.normal_texture_index) ||
			!has_texture(material.metallic_roughness_texture_index) || !has_texture(material.occlusion_texture_index) ||
			!has_texture(material.emissive_texture_index))
		{
			return false;
		}
		material_file.materials.resize(1);
		storeModel(key, asset::AssetManager::splitModel({}, std::move(material_file)));
		return true;
	}

	ModelUploads takePendingModelUploads(const std::function<bool(const std::string&)>& has_gpu_model)
	{
		// Workers can still be writing to the textures and LODs, even after a partial scheduling failure.
		if (!preparation_.accepted || (preparation_.completion && !preparation_.completion.succeeded())) return {};
		preparation_ = {};
		ModelUploads uploads;
		if (pending_models_.empty()) return uploads;
		uploads.reserve(pending_models_.size());
		const auto now = std::chrono::steady_clock::now();
		size_t deferred = 0;
		for (auto* pending : pending_models_)
		{
			auto& [path, model] = *pending;
			if (now < model.retry_at)
			{
				pending_models_[deferred++] = pending;
				continue;
			}
			if (has_gpu_model(path))
			{
				model.pending.reset();
				model.mesh_lods = {};
				continue;
			}
			prepareModelMeshLods(model, [](const asset::LoadedMeshData& mesh, asset::MeshLods& lods)
			{
				asset::prepareMeshLods(mesh, lods);
			});
			// A cache snapshot normally pins the GPU entry. A different renderer still needs its own texture payload.
			auto textures = model.pending ? std::move(*model.pending) : asset::AssetManager::importModel(path, true).textures;
			model.pending.reset();
			uploads.emplace(path, ModelUpload{ model.handle.data, std::move(textures), std::move(model.mesh_lods) });
		}
		pending_models_.resize(deferred);
		return uploads;
	}

	void retryModelUpload(const std::string& path, ModelUpload&& upload)
	{
		auto found = models_by_path_.find(path);
		if (found == models_by_path_.end() || found->second.handle.data != upload.model || found->second.pending) return;
		auto& model = found->second;
		model.pending = std::move(upload.textures);
		model.mesh_lods = std::move(upload.mesh_lods);
		model.retry_at = std::chrono::steady_clock::now() + std::chrono::seconds(1);
		pending_models_.push_back(&*found);
	}

	bool hasPendingModelUploads() const { return !pending_models_.empty(); }

	AssetPreparation scheduleAssetPreparation(core::JobManager& jobs, const std::function<bool(const std::string&)>& has_gpu_model)
	{
		if (preparation_.completion || !preparation_.accepted) return preparation_;

		// A scene may disappear before the workers run. Each accepted job pins the storage
		// behind its references independently of the final dependency job.
		const auto owner = shared_from_this();
		std::vector<core::JobHandle> preparation;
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
			const asset::LoadedModelData& model = *imported.handle.data;
			auto& textures = *imported.pending;
			prepareModelMeshLods(imported, [&](const asset::LoadedMeshData& mesh, asset::MeshLods& lods)
			{
				if (!preparation_.accepted) return;
				auto job = jobs.scheduleChecked("Prepare mesh LODs", [owner, &mesh, &lods]()
				{
					return asset::prepareMeshLods(mesh, lods);
				});
				if (job) preparation.push_back(std::move(job));
				else preparation_.accepted = false;
			});
			if (!preparation_.accepted) return preparation_;
			const std::vector<asset::MaterialTextureUsage> usage = asset::getMaterialTextureUsage(model.materials, textures.size());
			for (size_t index = 0; index < usage.size(); ++index)
			{
				asset::LoadedTextureData& texture = textures[index];
				if ((usage[index].srgb || usage[index].usesLinear()) && (!texture.pixel_data.empty() || !texture.encoded_data.empty()))
				{
					auto job = jobs.scheduleChecked("Prepare material texture", [owner, &texture, usage = usage[index], root = packaged_texture_root_]()
					{
						return asset::prepareMaterialTexture(texture, usage, root);
					});
					if (!job)
					{
						preparation_.accepted = false;
						return preparation_;
					}
					preparation.push_back(std::move(job));
				}
			}
		}
		if (preparation.empty())
		{
			return {};
		}

#ifndef BOREAL_DEPLOY
		preparation_.completion = jobs.schedule("Finish model asset preparation", [start, count = preparation.size()]()
		{
			const double milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
			LOG_INFO("Scene", "Finished {} texture and mesh preparation jobs in {:.2f} ms.", count, milliseconds);
		}, preparation);
#else
		preparation_.completion = jobs.schedule("Finish model asset preparation", []() {}, preparation);
#endif
		preparation_.accepted = static_cast<bool>(preparation_.completion);
		return preparation_;
	}

private:
	struct ImportedModel
	{
		asset::AssetHandle<asset::LoadedModelData> handle;
		std::optional<std::vector<asset::LoadedTextureData>> pending;
		std::unordered_map<uint64_t, const asset::LoadedMeshData*> opaque_meshes;
		std::vector<asset::MeshLods> mesh_lods;
		std::chrono::steady_clock::time_point retry_at{};
	};

	using ImportedModels = std::unordered_map<std::string, ImportedModel>;

private:
	template<class Prepare>
	static void prepareModelMeshLods(ImportedModel& imported, Prepare prepare)
	{
		if (!imported.mesh_lods.empty())
		{
			return;
		}
		const asset::LoadedModelData& model = *imported.handle.data;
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


	const asset::LoadedModelData& storeModel(const std::string& path, asset::ModelImport model, std::vector<asset::MeshLods> lods = {})
	{
		ImportedModel imported{ std::move(model.model), std::move(model.textures), {}, std::move(lods) };
		for (const asset::LoadedPrimitiveData& primitive : imported.handle.data->primitives)
		{
			const int32_t material = primitive.material_index;
			const auto& materials = imported.handle.data->materials;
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
		return *entry->second.handle.data;
	}

private:
	std::weak_ptr<const CpuAssetCache> cache_;
	ImportedModels models_by_path_;
	AssetPreparation preparation_;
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

const asset::LoadedModelData& ResourceManager::getOrLoadModel(const std::string&, const std::string& model_path, asset::AssetId id)
{
	return impl_->getOrLoadModel(model_path, id);
}


void ResourceManager::registerCookedModel(const std::string& key, asset::AssetId id, asset::LoadedModelData model)
{
	impl_->registerCookedModel(key, id, std::move(model));
}


void ResourceManager::prepareActorModels(const StaticMeshActor& actor) const
{
	for (const MeshSlot& slot : actor.getMeshRenderer().getMeshSlots())
	{
		if (slot.mesh.hasResourcePath())
		{
			impl_->getOrLoadModel(slot.mesh.resource_path);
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


void ResourceManager::retryModelUpload(const std::string& path, ModelUpload&& upload) const
{
	impl_->retryModelUpload(path, std::move(upload));
}


bool ResourceManager::hasPendingModelUploads() const
{
	return impl_->hasPendingModelUploads();
}


ResourceManager::AssetPreparation ResourceManager::scheduleAssetPreparation(core::JobManager& jobs,
	const std::function<bool(const std::string&)>& has_gpu_model)
{
	return impl_->scheduleAssetPreparation(jobs, has_gpu_model);
}


ResourceManager::ResourceManager()
	: impl_(std::make_shared<Impl>())
{
}

ResourceManager::~ResourceManager() = default;

} // namespace scene
