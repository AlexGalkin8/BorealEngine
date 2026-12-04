#pragma once

#include <engine/core/asset/modelloader.h>

#include <engine/core/jobs/jobmanager.h>

#include <memory>
#include <string>
#include <unordered_map>

namespace scene {

class ResourceManager
{
public:
	using LoadedModels = std::unordered_map<std::string, asset::LoadedModelData>;

	static std::unique_ptr<ResourceManager> create();

    const asset::LoadedModelData& getOrLoadModel(const std::string& model_name, const std::string& model_path);
	bool loadTerrainMaterial(const std::string& material_path);
	static std::string terrainMaterialResourceKey(const std::string& material_path);

	// The imported models are consumed by the renderer when it prepares the scene assets.
	LoadedModels takeLoadedModels() const;
	core::JobHandle scheduleTexturePreparation(core::JobManager& jobs, const std::function<bool(const std::string&)>& has_gpu_model);

	~ResourceManager();

private:
    ResourceManager();

    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace scene
