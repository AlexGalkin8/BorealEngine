#pragma once

#include <engine/asset/sceneasset.h>

#include <memory>
#include <set>
#include <string>


namespace scene {

class Scene;
class ResourceManager;

bool isTerrainMaterialSupported(const asset::LoadedMaterialData& material);

// Virtual paths keep the same terrain resource key across moves and undo/redo.
std::string terrainMaterialProductPath(asset::AssetId id);
asset::AssetId terrainMaterialProductId(const std::filesystem::path& path);

// Decode a reusable subtree with fresh scene-local IDs and shared geometry resources.
std::unique_ptr<Scene> loadModelBranch(const asset::AssetRegistry& registry, asset::Guid id, ResourceManager& resources);

// Resolve the same product graph for the editor and the packager as for runtime scene loading.
using SceneFiles = std::set<std::filesystem::path>;
bool resolveSceneProducts(const asset::AssetRegistry& registry, const asset::SceneAsset& scene, SceneFiles* files = nullptr);

}  // namespace scene
