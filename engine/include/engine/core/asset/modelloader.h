#pragma once

#include <engine/core/asset/assetallocator.h>
#include <engine/core/asset/modelnode.h>
#include <engine/core/asset/meshlod.h>

#include <cstdint>
#include <string>
#include <vector>


namespace asset {

struct LoadedMeshData
{
	struct Vertex
	{
		float position[3];
		float texcoord[2];
		float color[4];
		float normal[3];
		float tangent[4];
		float normal_texcoord[2];
		float metallic_roughness_texcoord[2];
		float emissive_texcoord[2];
		float occlusion_texcoord[2];
	};

	AssetVector<Vertex, EAssetMemoryPool::kMesh> vertices;
	AssetVector<uint32_t, EAssetMemoryPool::kMesh> indices;
};

enum class EMaterialTextureCompression : uint8_t
{
	kNone,
	kBC1,
	kBC3,
	kBC4,
	kBC5,
	kBC7,
};

struct MaterialTextureMips
{
	TexturePixels pixels;
	EMaterialTextureCompression compression = EMaterialTextureCompression::kNone;
};


struct LoadedTextureData
{
	uint32_t texture_index = 0;
	int32_t image_index = -1;
	std::string name;
	std::string uri;
	int32_t width = 0;
	int32_t height = 0;
	int32_t component_count = 0;
	TexturePixels pixel_data;
	TexturePixels encoded_data;
	MaterialTextureMips srgb_mips;
	MaterialTextureMips linear_mips;
};

enum class EAlphaMode : uint8_t
{
	kOpaque,
	kMask,
	kBlend,
};


struct LoadedMaterialData
{
	uint32_t material_index = 0;
	std::string name;
	int32_t base_color_texture_index = -1;
	bool clamp_base_color_u = false;
	int32_t emissive_texture_index = -1;
	int32_t occlusion_texture_index = -1;
	int32_t normal_texture_index = -1;
	int32_t metallic_roughness_texture_index = -1;
	int32_t specular_glossiness_texture_index = -1;
	float normal_scale = 1.0f;
	float occlusion_strength = 1.0f;
	float roughness_factor = 1.0f;
	float metallic_factor = 1.0f;
	float specular_factor[3] = { 1.0f, 1.0f, 1.0f };
	bool uses_specular_glossiness = false;
	EAlphaMode alpha_mode = EAlphaMode::kOpaque;
	bool double_sided = false;
	bool unlit = false;
	float alpha_cutoff = -1.0f;
	float emissive_factor[3] = {};
	float base_color_factor[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
};

struct LoadedPrimitiveData
{
	uint32_t mesh_index = 0;
	uint32_t primitive_index = 0;
	int32_t material_index = -1;
	LoadedMeshData mesh_data;
	MeshLods mesh_lods;
};

struct LoadedMeshInstance
{
	uint32_t mesh_index;
	math::Matrix4x4 transform;
	uint32_t node_index;
};

struct LoadedDirectionalLight
{
	math::Vector3 direction_to_light;
	math::Vector3 color;
	float intensity_lux;
};

struct LoadedPerspectiveCamera
{
	math::Vector3 position;
	math::Vector3 forward;
	math::Vector3 up;
	float fov_y;
	float aspect;
	float near_plane;
	float far_plane;
};

struct LoadedModelData
{
	std::vector<LoadedTextureData> textures;
	std::vector<LoadedMaterialData> materials;
	std::vector<LoadedPrimitiveData> primitives;
	std::vector<LoadedMeshInstance> mesh_instances;
	std::vector<ModelNode> nodes;
	std::vector<LoadedDirectionalLight> directional_lights;
	std::vector<LoadedPerspectiveCamera> perspective_cameras;
	bool use_node_transforms_by_default = false;
};

LoadedModelData loadModel(const std::string& file_path, bool defer_texture_decoding = false);

}  // namespace asset
