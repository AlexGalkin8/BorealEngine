#pragma once

#include <engine/asset/assetregistry.h>
#include <engine/core/asset/modelloader.h>
#include <engine/core/asset/hdrimageloader.h>

#include <memory>


namespace asset {

template<typename T>
struct AssetHandle
{
	AssetId id;
	std::shared_ptr<const T> data;

	explicit operator bool() const { return data != nullptr; }
	const T* operator->() const { return data.get(); }
};

// Cooked material indices refer to this local table. Its handles keep shared texture data alive.
struct ResolvedMaterial
{
	LoadedMaterialData parameters;
	std::vector<AssetHandle<LoadedTextureData>> textures;
};

// Aliasing handles pin the parent model. Ambiguous names are never resolved by array order.
struct ModelProducts
{
	std::map<AssetId, AssetHandle<LoadedPrimitiveData>> meshes;
	std::map<AssetId, AssetHandle<LoadedMaterialData>> materials;
	std::map<AssetId, AssetHandle<LoadedTextureData>> textures;
	std::vector<std::string> conflicts;
};

ModelProducts indexModelProducts(const AssetHandle<LoadedModelData>& model);

// Geometry can be shared across scenes. Texture staging belongs to exactly one upload.
struct ModelImport
{
	AssetHandle<LoadedModelData> model;
	std::optional<std::vector<LoadedTextureData>> textures;
};

// Scope one manager to an import snapshot. CPU handles can outlive the snapshot.
// GPU residency and upload scheduling remain with the renderer and scene.
class AssetManager
{
public:
	explicit AssetManager(const AssetRegistry& registry) : registry_(registry) {}
	AssetManager(AssetRegistry&&) = delete;
	AssetHandle<LoadedPrimitiveData> loadMesh(AssetId id);
	AssetHandle<ResolvedMaterial> loadMaterialWithTextures(AssetId id);
	AssetHandle<LoadedMaterialData> loadMaterial(AssetId id);
	AssetHandle<LoadedModelData> loadModel(AssetId id);
	AssetHandle<LoadedHdrImage> loadEnvironment(AssetId id);
	AssetHandle<LoadedTextureData> loadTexture(AssetId id);
	static ModelImport prepareModel(AssetId id, const std::string& path, std::shared_ptr<const LoadedModelData> cached = {});
	static ModelImport splitModel(AssetId id, LoadedModelData data);

	static LoadedModelData importModel(const std::string& path, bool defer_textures);
	static std::optional<LoadedTextureData> importTexture(const std::filesystem::path& source, const AssetMetadata& metadata);
	static LoadedModelData importMaterial(const std::string& path);

private:
	const AssetRegistry& registry_;
	std::map<AssetId, std::weak_ptr<const ResolvedMaterial>> materials_;
	std::map<AssetId, std::weak_ptr<const LoadedPrimitiveData>> meshes_;
	std::map<AssetId, std::weak_ptr<const LoadedModelData>> models_;
	std::map<AssetId, std::weak_ptr<const LoadedHdrImage>> environments_;
	std::map<AssetId, std::weak_ptr<const LoadedTextureData>> textures_;
};

}  // namespace asset
