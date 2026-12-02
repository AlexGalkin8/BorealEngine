#pragma once

#include <memory>
#include <string>
#include <vector>


namespace platform {
class IInput;
}  // namespace platform

namespace scene {
class Scene;
class ResourceManager;
class StaticMeshActor;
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
	static std::vector<std::string> listSceneNames(const std::string& data_root_path);
	static std::unique_ptr<Scene> loadFromFile(const std::string& scene_name, const std::string& data_root_path = "",
		platform::IInput* input = nullptr);
	static std::unique_ptr<Scene> loadFromFile(const std::string& scene_name, ResourceManager& resource_manager, const std::string& data_root_path, platform::IInput* input = nullptr);
	static ModelImportResult addModel(Scene& scene, const std::string& model_path, const std::string& actor_name,
		EModelImportMode mode = EModelImportMode::kModelOnly);
	static void populateSceneActorsFromGltf(Scene& scene, const std::string& gltf_file_path);
	static void populateSceneActorsFromGltf(Scene& scene, const std::string& gltf_file_path, ResourceManager& resource_manager);
};

} // namespace scene
