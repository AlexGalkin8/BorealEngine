#pragma once

#include <engine/core/asset/gltfloader.h>
#include <engine/render/interface/common.h>

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>


namespace scene {
struct MeshHandle;
class ResourceManager;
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

struct RenderMesh
{
	IBuffer* vertex_buffer = nullptr;
	IBuffer* index_buffer = nullptr;
	ITexture* base_color_texture = nullptr;
	ITexture* normal_texture = nullptr;
	ITexture* material_texture = nullptr;
	ITexture* emissive_texture = nullptr;
	ITexture* occlusion_texture = nullptr;
	MaterialConstants material;
	math::Vector3 bounds_center{};
	asset::EAlphaMode alpha_mode = asset::EAlphaMode::kOpaque;
	bool double_sided = false;
	uint32_t vertex_stride = 0;
	uint32_t index_count = 0;
};

class RenderMeshCache
{
public:
	RenderMeshCache(GpuResourceManager& resources, ITexture& default_white_texture);

	bool hasFile(const std::string& path) const { return files_.contains(path); }
	FenceValue prepareModels(const scene::ResourceManager& scene_resources, IRenderDevice& render_device);
	const RenderMesh* getOrCreate(const scene::MeshHandle& mesh);

private:
	struct MaterialTextures
	{
		ITexture* srgb = nullptr;
		ITexture* linear = nullptr;
	};

	struct FileEntry
	{
		std::vector<asset::LoadedPrimitiveData> primitives;
		std::vector<asset::LoadedMaterialData> materials;
		std::vector<MaterialTextures> textures;
	};

	FileEntry prepareFile(asset::LoadedModelData model, ICommandList* commands);

private:
	GpuResourceManager& resources_;
	ITexture& default_white_texture_;
	std::unordered_map<std::string, RenderMesh> render_meshes_;
	std::unordered_map<std::string, FileEntry> files_;
};

}  // namespace render
