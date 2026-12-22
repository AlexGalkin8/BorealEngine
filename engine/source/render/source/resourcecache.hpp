#pragma once

#include <engine/core/asset/gltfloader.h>
#include <engine/core/asset/meshlod.h>
#include <engine/render/interface/gpuresourcemanager.h>

#ifndef BOREAL_DEPLOY
#include <engine/render/resourcecachestats.h>
#endif

#include <array>
#include <compare>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>


namespace scene {
class ResourceManager;
struct CpuAssetCache;
}  // namespace scene

namespace render {

class ICommandList;
class IRenderDevice;
struct VideoMemorySegment;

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

using TextureHandle = std::shared_ptr<ITexture>;
using MeshHandle = std::shared_ptr<const RenderMesh>;


// The renderer retains models across scene transitions. Mesh handles alias the model
// so geometry, LODs and all material bindings stay alive together.
class ResourceCache
{
public:
	using SceneOwner = std::weak_ptr<const scene::ResourceManager>;

	struct MaterialTextures
	{
		TextureHandle srgb;
		TextureHandle linear;
	};

	struct Geometry
	{
		RenderMesh mesh;
		UniqueBuffer vertices;
		UniqueBuffer indices;
	};

	struct Model
	{
		std::shared_ptr<const asset::LoadedModelData> model;
		std::vector<MaterialTextures> textures;
		std::vector<asset::MeshLods> mesh_lods;
		std::unordered_map<uint64_t, Geometry> primitives;
		FenceValue last_use = 0;
	};

	std::shared_ptr<Model> findModel(const std::string& path) const
	{
		const auto it = models_.find(path);
		return it == models_.end() ? nullptr : it->second;
	}

	std::shared_ptr<const scene::CpuAssetCache> snapshotCpuAssets() const;
	bool pinModel(const SceneOwner& owner, const std::string& path);
	Model& addModel(const SceneOwner& owner, const std::string& path, Model model);
#ifndef BOREAL_DEPLOY
	ResourceCacheStats getStats() const;
#endif
	void retireScenes(FenceValue fence);
	bool trim(const VideoMemorySegment& memory, const IRenderDevice& device);

	TextureHandle getOrCreateTexture(GpuResourceManager& resources, const asset::LoadedTextureData& texture,
		const asset::MaterialTextureMips& mips, bool srgb, ICommandList& commands);

private:
	struct TextureKey
	{
		uint32_t width;
		uint32_t height;
		ETextureFormat format;
		size_t bytes;
		size_t first_hash;
		size_t second_hash;

		auto operator<=>(const TextureKey&) const = default;
	};

#ifndef BOREAL_DEPLOY
	ResourceCacheStats counters_;
#endif
	std::unordered_map<std::string, std::shared_ptr<Model>> models_;
	std::map<SceneOwner, std::vector<std::shared_ptr<Model>>, std::owner_less<>> scene_models_;
	std::map<TextureKey, std::weak_ptr<ITexture>> textures_;
};

}  // namespace render
