#pragma once

#include <engine/core/asset/gltfloader.h>

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>


namespace scene {
struct MeshHandle;
}  // namespace scene


namespace render {

class GpuResourceManager;
class IBuffer;
class ITexture;


struct MaterialConstants
{
	float base_color_factor[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	float normal_scale = 0.0f;
	float roughness_factor = 1.0f;
	float metallic_factor = 1.0f;
	uint32_t has_metallic_roughness_texture = 0;
};

struct RenderMesh
{
	IBuffer* vertex_buffer = nullptr;
	IBuffer* index_buffer = nullptr;
	ITexture* base_color_texture = nullptr;
	ITexture* normal_texture = nullptr;
	ITexture* metallic_roughness_texture = nullptr;
	MaterialConstants material;
	uint32_t vertex_stride = 0;
	uint32_t index_count = 0;
};

class RenderMeshCache
{
public:
	RenderMeshCache(GpuResourceManager& resources, ITexture& default_white_texture);

	const RenderMesh* getOrCreate(const scene::MeshHandle& mesh);

private:
	struct MaterialTextures
	{
		ITexture* base_color = nullptr;
		ITexture* linear = nullptr;
	};

	struct FileEntry
	{
		std::vector<asset::LoadedPrimitiveData> primitives;
		std::vector<asset::LoadedMaterialData> materials;
		std::vector<MaterialTextures> textures;
	};

	FileEntry loadFile(const std::string& path);

private:
	GpuResourceManager& resources_;
	ITexture& default_white_texture_;
	std::unordered_map<std::string, RenderMesh> render_meshes_;
	std::unordered_map<std::string, FileEntry> files_;
};

}  // namespace render
