#pragma once

#include "resourcecache.hpp"
#include "interface/gpuresourcemanager.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>


namespace scene {
struct MeshHandle;
class Scene;
class Terrain;
struct TerrainMaterial;
struct FoliageLayer;
}  // namespace scene


namespace render {

class GpuResourceManager;
class IBuffer;
class ICommandList;
class IRenderDevice;
class ITexture;


struct TerrainMeshes
{
	std::span<const RenderMesh> meshes;
	bool changed = false;
	const RenderMesh* cover = nullptr;
	float cover_uv_scale = 0.0f;
};

struct TerrainCoverConstants
{
	MaterialConstants material;
	float uv_scale;
};

static_assert(sizeof(TerrainCoverConstants) == 15 * sizeof(uint32_t));

struct FoliageInstances
{
	const IBuffer* buffer = nullptr;
	uint32_t count = 0;
	bool changed = false;
};


class RenderMeshCache
{
public:
	struct MeshResult
	{
		MeshHandle mesh;
		bool allocation_failed = false;
	};

public:
	RenderMeshCache(IRenderDevice& render_device, ITexture& default_white_texture);
	~RenderMeshCache();

#ifndef BOREAL_DEPLOY
	ResourceCacheStats getResourceCacheStats() const { return cache_.getStats(); }
#endif
	std::shared_ptr<const scene::CpuAssetCache> snapshotCpuAssets() const { return cache_.snapshotCpuAssets(); }
	bool hasFile(const std::string& path) const { return cache_.findModel(path) != nullptr; }
	FenceValue prepareModels(const scene::Scene& scene);
	void endFrame(FenceValue fence);
	MeshResult getOrCreate(const scene::MeshHandle& mesh);
	TerrainMeshes prepareTerrain(const scene::Terrain* terrain, const scene::TerrainMaterial& material, const scene::TerrainMaterial& cover,
		FenceValue last_use);
	FoliageInstances prepareFoliage(const std::shared_ptr<const scene::Terrain>& terrain,
		const std::shared_ptr<const scene::FoliageLayer>& layer, FenceValue last_use);

private:
	using FileEntry = ResourceCache::Model;
	using MaterialTextures = ResourceCache::MaterialTextures;

	UniqueBuffer createTerrainIndexBuffer();
	void retireTerrain(FenceValue last_use);
	void applyTerrainMaterial(const std::shared_ptr<FileEntry>& file);
	void applyMaterial(RenderMesh& mesh, const FileEntry* file, int32_t material_index) const;
	FileEntry prepareFile(std::shared_ptr<const asset::LoadedModelData> model, std::span<asset::LoadedTextureData> textures,
		const std::filesystem::path& package_root, ICommandList& commands);
	const RenderMesh* uploadMesh(uint64_t key, FileEntry& file, const asset::LoadedPrimitiveData& primitive, ICommandList& commands);

private:
	IRenderDevice& render_device_;
	GpuResourceManager& resources_;
	ITexture& default_white_texture_;
	ResourceCache cache_;
	std::chrono::steady_clock::time_point next_budget_check_{};
	UniqueBuffer terrain_index_buffer_;
	std::shared_ptr<FileEntry> terrain_material_file_ = nullptr;
	std::shared_ptr<FileEntry> terrain_cover_file_ = nullptr;
	RenderMesh terrain_cover_mesh_;
	float terrain_cover_tile_size_ = 0.0f;
	float terrain_tile_size_meters_ = 1.0f;
	// RenderMesh borrows the shared indices and the corresponding chunk vertex buffer.
	std::vector<UniqueBuffer> terrain_vertex_buffers_;
	std::vector<RenderMesh> terrain_meshes_;
	std::vector<uint64_t> terrain_chunk_revisions_;
	std::shared_ptr<const scene::Terrain> foliage_terrain_;
	std::shared_ptr<const scene::FoliageLayer> foliage_layer_;
	UniqueBuffer foliage_instances_buffer_;
	uint32_t foliage_instance_count_ = 0;
};

}  // namespace render
