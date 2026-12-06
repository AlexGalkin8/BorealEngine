#include <engine/scene/resourcemanager.h>

#include <engine/core/asset/gltfloader.h>
#include <engine/core/asset/texturemips.h>
#include <engine/core/utility/log.h>

#include <chrono>
#include <utility>


namespace scene {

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
	const asset::LoadedModelData& getOrLoadModel(const std::string& model_name, const std::string& model_path)
	{
		(const std::string&)model_name;

		auto it = models_by_path_.find(model_path);
		if (it != models_by_path_.end()) {
			return it->second;
		}

		auto inserted = models_by_path_.emplace(model_path, asset::loadModel(model_path));
		return inserted.first->second;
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
		models_by_path_.emplace(key, std::move(material_file));
		return true;
	}

	LoadedModels takeLoadedModels()
	{
		return std::exchange(models_by_path_, {});
	}

	core::JobHandle scheduleTexturePreparation(core::JobManager& jobs, const std::function<bool(const std::string&)>& has_gpu_model)
	{
		std::vector<core::JobHandle> preparation;
#ifndef BOREAL_DEPLOY
		const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
#endif
		for (auto& [path, model] : models_by_path_)
		{
			if (has_gpu_model(path))
			{
				continue;
			}
			const std::vector<asset::MaterialTextureUsage> usage = asset::getMaterialTextureUsage(model);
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
	LoadedModels models_by_path_;
};

std::unique_ptr<ResourceManager> ResourceManager::create()
{
	return std::unique_ptr<ResourceManager>(new ResourceManager());
}

const asset::LoadedModelData& ResourceManager::getOrLoadModel(const std::string& model_name, const std::string& model_path)
{
	return impl_->getOrLoadModel(model_name, model_path);
}

bool ResourceManager::loadTerrainMaterial(const std::string& material_path)
{
	return impl_->loadTerrainMaterial(material_path);
}


std::string ResourceManager::terrainMaterialResourceKey(const std::string& material_path)
{
	return "terrain material:" + material_path;
}


ResourceManager::LoadedModels ResourceManager::takeLoadedModels() const
{
	return impl_->takeLoadedModels();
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
