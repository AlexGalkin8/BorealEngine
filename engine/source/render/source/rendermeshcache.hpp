#pragma once

#include <engine/core/asset/gltfloader.h>
#include <engine/core/asset/meshlod.h>
#include <engine/render/interface/common.h>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>


namespace scene {
struct MeshHandle;
class ResourceManager;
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


enum class EMaterialTextureType : uint32_t
{
	kNone = 0,
	kMetallicRoughness = 1,
	kSpecularGlossiness = 2,
};


inline constexpr uint32_t kMaterialFlagClampBaseColorU = 1u << 0;
inline constexpr uint32_t kMaterialFlagUnlit = 1u << 1;
inline constexpr uint32_t kMaterialFlagSpecularGlossiness = 1u << 2;
inline constexpr uint32_t kMaterialFlagNormalXY = 1u << 3;
inline constexpr uint32_t kMaterialSpecularFactorShift = 8;


struct MaterialConstants
{
	float base_color_factor[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	float emissive_factor[3] = {};
	float normal_scale = 0.0f;
	float roughness_factor = 1.0f;
	float metallic_factor = 1.0f;
	EMaterialTextureType material_texture_type = EMaterialTextureType::kNone;
	float alpha_cutoff = -1.0f;
	uint32_t flags = 0;
	float occlusion_strength = 0.0f;
};

static_assert(sizeof(MaterialConstants) == 14 * sizeof(uint32_t));

struct MeshLodRange
{
	uint32_t first_index = 0;
	uint32_t index_count = 0;
	float error = 0.0f;
};

struct RenderMesh
{
	bool hasRayTracingGeometry() const { return source_geometry && alpha_mode == asset::EAlphaMode::kOpaque; }

	IBuffer* vertex_buffer = nullptr;
	IBuffer* index_buffer = nullptr;
	ITexture* base_color_texture = nullptr;
	ITexture* normal_texture = nullptr;
	ITexture* material_texture = nullptr;
	ITexture* emissive_texture = nullptr;
	ITexture* occlusion_texture = nullptr;
	MaterialConstants material;
	math::Vector3 bounds_center{};
	math::Vector3 bounds_half_extents{};
	asset::EAlphaMode alpha_mode = asset::EAlphaMode::kOpaque;
	bool double_sided = false;
	uint32_t vertex_stride = 0;
	uint32_t index_count = 0;
	std::array<MeshLodRange, asset::kMeshLodCount> lods{};
	const asset::LoadedMeshData* source_geometry = nullptr;
	const asset::MeshLods* source_lods = nullptr;
};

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
		const RenderMesh* mesh = nullptr;
		bool allocation_failed = false;
	};

public:
	RenderMeshCache(IRenderDevice& render_device, ITexture& default_white_texture);

	bool hasFile(const std::string& path) const { return files_.contains(path); }
	FenceValue prepareModels(const scene::ResourceManager& scene_resources);
	MeshResult getOrCreate(const scene::MeshHandle& mesh);
	TerrainMeshes prepareTerrain(const scene::Terrain* terrain, const scene::TerrainMaterial& material, const scene::TerrainMaterial& cover,
		IRenderDevice& render_device, FenceValue last_use);
	FoliageInstances prepareFoliage(const std::shared_ptr<const scene::Terrain>& terrain,
		const std::shared_ptr<const scene::FoliageLayer>& layer, FenceValue last_use);

private:
	struct MaterialTextures
	{
		ITexture* srgb = nullptr;
		ITexture* linear = nullptr;
	};

	struct FileEntry
	{
		std::shared_ptr<const asset::LoadedModelData> model;
		std::vector<MaterialTextures> textures;
		std::vector<asset::MeshLods> mesh_lods;
	};

	struct RetiredBuffer
	{
		IBuffer* buffer;
		FenceValue last_use;
	};

	bool prepareTerrainIndexBuffer();
	void applyTerrainMaterial(const FileEntry* file);
	void applyMaterial(RenderMesh& mesh, const FileEntry* file, int32_t material_index) const;
	FileEntry prepareFile(std::shared_ptr<const asset::LoadedModelData> model, std::span<asset::LoadedTextureData> textures,
		const std::filesystem::path& package_root, ICommandList& commands);
	const RenderMesh* uploadMesh(const std::string& key, FileEntry& file, const asset::LoadedPrimitiveData& primitive, ICommandList& commands);

private:
	IRenderDevice& render_device_;
	GpuResourceManager& resources_;
	ITexture& default_white_texture_;
	std::unordered_map<std::string, RenderMesh> render_meshes_;
	std::unordered_map<std::string, FileEntry> files_;
	IBuffer* terrain_index_buffer_ = nullptr;
	const FileEntry* terrain_material_file_ = nullptr;
	const FileEntry* terrain_cover_file_ = nullptr;
	RenderMesh terrain_cover_mesh_;
	float terrain_cover_tile_size_ = 0.0f;
	float terrain_tile_size_meters_ = 1.0f;
	std::vector<RenderMesh> terrain_meshes_;
	std::vector<uint64_t> terrain_chunk_revisions_;
	std::shared_ptr<const scene::Terrain> foliage_terrain_;
	std::shared_ptr<const scene::FoliageLayer> foliage_layer_;
	IBuffer* foliage_instances_buffer_ = nullptr;
	uint32_t foliage_instance_count_ = 0;
	std::vector<RetiredBuffer> retired_buffers_;
};

}  // namespace render
