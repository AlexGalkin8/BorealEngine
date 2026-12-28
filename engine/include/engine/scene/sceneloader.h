#pragma once

#include <engine/asset/assetid.h>

#include <memory>
#include <string>
#include <vector>


namespace platform {
class IInput;
}  // namespace platform

namespace scene {
class Scene;
class ResourceManager;
struct CpuAssetCache;
class StaticMeshActor;
struct FoliageLayer;
}


namespace scene {

enum class EModelImportMode
{
	kModelOnly,
	kIncludeCameraAndLight,
};

struct ModelImportResult
{
	std::shared_ptr<StaticMeshActor> actor;
	bool imported_camera = false;
	bool imported_directional_light = false;
};

class SceneLoader
{
public:
	static std::unique_ptr<Scene> loadByGuid(asset::Guid guid, const std::string& data_root_path, platform::IInput* input = nullptr);
	static std::vector<std::string> listSceneNames(const std::string& data_root_path);
	static std::unique_ptr<Scene> loadFromFile(const std::string& scene_name, const std::string& data_root_path = "",
		platform::IInput* input = nullptr, const std::shared_ptr<const CpuAssetCache>& cache = {});
	static std::unique_ptr<Scene> loadFromFile(const std::string& scene_name, ResourceManager& resource_manager, const std::string& data_root_path, platform::IInput* input = nullptr);
	static std::shared_ptr<StaticMeshActor> createModelActor(ResourceManager& resource_manager, const std::string& model_path,
		const std::string& actor_name);
	static ModelImportResult addModel(Scene& scene, const std::string& model_path, const std::string& actor_name,
		EModelImportMode mode = EModelImportMode::kModelOnly);
	static std::shared_ptr<FoliageLayer> createFoliageLayer(ResourceManager& resource_manager, const std::string& data_root_path,
		const std::string& asset_path, bool allow_unavailable_asset = false);
	static void populateSceneActorsFromGltf(Scene& scene, const std::string& gltf_file_path);
	static void populateSceneActorsFromGltf(Scene& scene, const std::string& gltf_file_path, ResourceManager& resource_manager);
};

} // namespace scene
