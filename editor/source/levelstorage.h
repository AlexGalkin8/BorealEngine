#pragma once

#include <engine/math/matrix.h>
#include <engine/scene/scene.h>

#include <filesystem>
#include <map>
#include <set>
#include <memory>
#include <string>
#include <utility>
#include <vector>


namespace asset {
class AssetRegistry;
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
	// Presentation only. Placed models do not depend on their source file.
	std::set<asset::Guid> model_roots;
	std::map<asset::Guid, asset::Guid> model_families;
	std::map<std::weak_ptr<scene::StaticMeshActor>, size_t, std::owner_less<>> actor_folders;
	std::map<std::weak_ptr<scene::StaticMeshActor>, std::string, std::owner_less<>> model_entries;
	// Retain IDs for previously selected environment and layer paths across undo/redo.
	std::map<std::pair<std::string, std::string>, std::string> asset_ids;
};


struct ModelPlacement
{
	std::vector<scene::TransformGroup> groups;
	std::vector<std::shared_ptr<scene::StaticMeshActor>> meshes;
	std::vector<scene::PointLight> points;
	std::vector<scene::AreaLight> areas;

	bool apply(scene::Scene& level) const;
	void undo(scene::Scene& level) const;
};

std::shared_ptr<ModelPlacement> captureModel(const scene::Scene& scene, asset::Guid root, bool duplicate);
bool saveModel(const std::filesystem::path& root, const std::filesystem::path& relative, const scene::Scene& level,
	asset::Guid group, std::string& error);
std::shared_ptr<ModelPlacement> placeModel(const asset::AssetRegistry& registry, asset::Guid id, scene::Scene& level,
	const math::Transform& world, std::string& error);
bool prepareTerrainMaterial(const asset::AssetRegistry& registry, asset::AssetId id, scene::Scene& level, scene::TerrainMaterial& material);

bool createLevelFile(const std::filesystem::path& path, const std::string& name);
OutlinerLayout loadOutlinerLayout(const std::filesystem::path& path, const scene::Scene& scene);
bool saveLevel(const std::filesystem::path& path, const scene::Scene& scene, OutlinerLayout& outliner, std::string& error_message);
bool setStartupLevel(const std::filesystem::path& path, const std::string& name);

} // namespace editor
