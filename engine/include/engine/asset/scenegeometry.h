#pragma once

#include <engine/asset/assetregistry.h>
#include <engine/asset/compression.h>
#include <engine/core/asset/modelloader.h>

#include <set>
#include <span>


namespace asset {

// Per-scene hierarchy. Meshes and materials remain independently addressable products.
struct SceneHierarchy
{
	Guid guid;
	std::vector<uint8_t> document;
};

struct MeshReference
{
	AssetId mesh;
	uint32_t material = 0;

	std::string key() const;
	static std::optional<MeshReference> parse(const std::filesystem::path& filename);
};

using ProductFiles = std::set<std::filesystem::path>;
std::optional<MeshReference> defaultMeshReference(const AssetRegistry& registry, AssetId mesh);
bool loadSceneMeshes(const AssetRegistry& registry, std::span<const MeshReference> refs, LoadedModelData& model, ProductFiles* files);
bool loadSceneMesh(const AssetRegistry& registry, MeshReference ref, LoadedModelData& model, ProductFiles* files = nullptr);
// Editor previews need mesh instances without decoding the full material and texture set.
bool decodeHierarchyGeometry(const AssetRegistry& registry, const SceneHierarchy& product, LoadedModelData& model);
bool decodeSceneHierarchy(const AssetRegistry& registry, const SceneHierarchy& product, LoadedModelData& model, ProductFiles* files = nullptr);
bool loadMaterialAsset(const AssetRegistry& registry, AssetId id, LoadedModelData& model, ProductFiles* files = nullptr);

}  // namespace asset
