#pragma once

#include <engine/math/matrix.h>

#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>


namespace scene {
class Scene;
class StaticMeshActor;
}


namespace editor
{

math::Vector3 translateRotationToEulerDegrees(const math::Matrix4x4& matrix);
struct OutlinerFolder
{
	std::string label;
	size_t parent = 0;
};


struct OutlinerLayout
{
	std::vector<OutlinerFolder> folders;
	std::map<std::weak_ptr<scene::StaticMeshActor>, size_t, std::owner_less<>> actor_folders;
	std::map<std::weak_ptr<scene::StaticMeshActor>, std::string, std::owner_less<>> model_entries;
};


bool createLevelFile(const std::filesystem::path& path, const std::string& name);
OutlinerLayout loadOutlinerLayout(const std::filesystem::path& path, const scene::Scene& scene);
bool saveLevel(const std::filesystem::path& path, const scene::Scene& scene, const OutlinerLayout& outliner, std::string& error_message);
bool setStartupLevel(const std::filesystem::path& path, const std::string& name);

} // namespace editor
