#pragma once

#include <engine/asset/assetid.h>
#include <engine/core/asset/meshlod.h>
#include <engine/core/asset/modelloader.h>

#include <engine/core/jobs/jobmanager.h>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>

namespace scene {

class StaticMeshActor;
struct MeshHandle;

// Immutable for the duration of a level import. Entries borrow no renderer state.
struct CpuAssetCache
{
	std::unordered_map<std::string, std::shared_ptr<const asset::LoadedModelData>> models;
};


class ResourceManager
{
public:
	struct ModelUpload
	{
		std::shared_ptr<const asset::LoadedModelData> model;
		std::vector<asset::LoadedTextureData> textures;
		std::vector<asset::MeshLods> mesh_lods;
	};

	using ModelUploads = std::unordered_map<std::string, ModelUpload>;

	// An accepted batch with no job needs no preparation. A rejected batch must be discarded.
	struct AssetPreparation
	{
		core::JobHandle completion;
		bool accepted = true;
	};

public:
	static std::unique_ptr<ResourceManager> create();

	uint64_t getGeometryRevision() const;
	const std::filesystem::path& getPackagedTextureRoot() const;
	const asset::LoadedMeshData* findOpaqueMesh(const MeshHandle& mesh) const;
    const asset::LoadedModelData& getOrLoadModel(const std::string& model_name, const std::string& model_path, asset::AssetId id = {});
	void registerCookedModel(const std::string& key, asset::AssetId id, asset::LoadedModelData model);
	void prepareActorModels(const StaticMeshActor& actor) const;
	bool loadTerrainMaterial(const std::string& material_path);
	static std::string terrainMaterialResourceKey(const std::string& material_path);
	void setCpuAssetCache(std::weak_ptr<const CpuAssetCache> cache);
	void setPackagedTextureRoot(std::filesystem::path root);

	// Geometry stays shared after the texture upload payload is transferred to the renderer.
	ModelUploads takePendingModelUploads(const std::function<bool(const std::string&)>& has_gpu_model) const;
	// Return an incomplete GPU upload without losing the cooked texture payload or LODs.
	void retryModelUpload(const std::string& path, ModelUpload&& upload) const;
	bool hasPendingModelUploads() const;

	// Owner thread only. Repeated calls share the pending batch until its uploads are consumed.
	[[nodiscard]] AssetPreparation scheduleAssetPreparation(core::JobManager& jobs, const std::function<bool(const std::string&)>& has_gpu_model);

	ResourceManager(const ResourceManager&) = delete;
	ResourceManager& operator=(const ResourceManager&) = delete;

	~ResourceManager();

private:
	ResourceManager();

	class Impl;
	std::shared_ptr<Impl> impl_;
};

} // namespace scene
