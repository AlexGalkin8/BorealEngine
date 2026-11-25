#include "rendermeshcache.hpp"

#include "interface/gpuresourcemanager.h"

#include <engine/core/utility/assert.h>
#include <engine/scene/actor.h>

#include <algorithm>


namespace render {

static ITexture* createTextureFromLoadedTextureData(
	GpuResourceManager& resources,
	const asset::LoadedTextureData& loaded_texture,
	ETextureFormat format)
{
	if (loaded_texture.width <= 0 || loaded_texture.height <= 0)
	{
		return nullptr;
	}

	if (loaded_texture.component_count != 3 && loaded_texture.component_count != 4)
	{
		return nullptr;
	}

	const uint32_t width = static_cast<uint32_t>(loaded_texture.width);
	const uint32_t height = static_cast<uint32_t>(loaded_texture.height);
	const uint32_t source_channels = static_cast<uint32_t>(loaded_texture.component_count);
	const size_t expected_source_size = static_cast<size_t>(width) * static_cast<size_t>(height) * static_cast<size_t>(source_channels);
	if (loaded_texture.pixel_data.size() < expected_source_size)
	{
		return nullptr;
	}

	ITexture::Desc texture_desc = {};
	texture_desc.width = width;
	texture_desc.height = height;
	texture_desc.depth = 1;
	texture_desc.mipCount = 1;
	texture_desc.format = format;

	ITexture* texture = resources.createTexture(texture_desc);
	ASSERT_MSG_RETURN_NULL(texture != nullptr, "Failed to create material texture");

	const uint32_t pixel_count = width * height;
	std::vector<uint8_t> rgba_pixels(static_cast<size_t>(pixel_count) * 4ull, 255);
	for (uint32_t i = 0; i < pixel_count; ++i)
	{
		const size_t src_base = static_cast<size_t>(i) * source_channels;
		const size_t dst_base = static_cast<size_t>(i) * 4ull;
		rgba_pixels[dst_base + 0] = loaded_texture.pixel_data[src_base + 0];
		rgba_pixels[dst_base + 1] = loaded_texture.pixel_data[src_base + 1];
		rgba_pixels[dst_base + 2] = loaded_texture.pixel_data[src_base + 2];
		rgba_pixels[dst_base + 3] = (source_channels == 4) ? loaded_texture.pixel_data[src_base + 3] : 255;
	}

	texture->uploadPixels(rgba_pixels.data(), static_cast<uint32_t>(rgba_pixels.size()));
	return texture;
}


RenderMeshCache::RenderMeshCache(GpuResourceManager& resources, ITexture& default_white_texture)
	: resources_(resources)
	, default_white_texture_(default_white_texture)
{}


const RenderMesh* RenderMeshCache::getOrCreate(const scene::MeshHandle& mesh)
{
	if (!mesh.hasResourcePath())
	{
		return nullptr;
	}

	const std::string mesh_cache_key = mesh.resource_path + "#m" + std::to_string(mesh.mesh_index) + "p" + std::to_string(mesh.primitive_index);
	auto it = render_meshes_.find(mesh_cache_key);
	if (it != render_meshes_.end())
	{
		return &it->second;
	}

	const auto file_cache_it = files_.find(mesh.resource_path);
	const FileEntry& file = file_cache_it != files_.end() ? file_cache_it->second
		: files_.emplace(mesh.resource_path, loadFile(mesh.resource_path)).first->second;
	const std::vector<asset::LoadedPrimitiveData>& cached_primitives = file.primitives;
	auto primitive_it = std::find_if(cached_primitives.begin(), cached_primitives.end(), [&mesh](const asset::LoadedPrimitiveData& entry)
	{
		return entry.mesh_index == mesh.mesh_index && entry.primitive_index == mesh.primitive_index;
	});
	ASSERT_MSG_RETURN(primitive_it != cached_primitives.end(), nullptr, "Requested primitive was not found in glTF cache");

	const asset::LoadedMeshData& loaded_mesh = primitive_it->mesh_data;
	ASSERT_MSG_RETURN(!loaded_mesh.vertices.empty() && !loaded_mesh.indices.empty(), nullptr, "Failed to load mesh data from glTF file");

	RenderMesh gpu_data{};
	gpu_data.vertex_stride = sizeof(asset::LoadedMeshData::Vertex);
	gpu_data.index_count = static_cast<uint32_t>(loaded_mesh.indices.size());
	gpu_data.base_color_texture = &default_white_texture_;
	gpu_data.normal_texture = &default_white_texture_;
	gpu_data.material_texture = &default_white_texture_;

	const std::vector<asset::LoadedMaterialData>& materials = file.materials;
	const std::vector<MaterialTextures>& textures = file.textures;
	if (primitive_it->material_index >= 0 && static_cast<uint32_t>(primitive_it->material_index) < materials.size())
	{
		const asset::LoadedMaterialData& material = materials[primitive_it->material_index];
		std::copy_n(material.base_color_factor, 4, gpu_data.material.base_color_factor);
		gpu_data.material.roughness_factor = material.roughness_factor;
		gpu_data.material.metallic_factor = material.metallic_factor;
		gpu_data.material.alpha_cutoff = material.alpha_cutoff;
		if (material.base_color_texture_index >= 0 && static_cast<uint32_t>(material.base_color_texture_index) < textures.size())
		{
			ITexture* texture = textures[material.base_color_texture_index].base_color;
			if (texture != nullptr)
			{
				gpu_data.base_color_texture = texture;
			}
		}
		if (material.normal_texture_index >= 0 && static_cast<size_t>(material.normal_texture_index) < textures.size())
		{
			ITexture* texture = textures[material.normal_texture_index].linear;
			if (texture)
			{
				gpu_data.normal_texture = texture;
				gpu_data.material.normal_scale = material.normal_scale;
			}
		}
		const bool uses_specular_glossiness = material.specular_glossiness_texture_index >= 0;
		const int32_t material_index = uses_specular_glossiness
			? material.specular_glossiness_texture_index : material.metallic_roughness_texture_index;
		if (material_index >= 0 && static_cast<size_t>(material_index) < textures.size())
		{
			ITexture* texture = textures[material_index].linear;
			if (texture)
			{
				gpu_data.material_texture = texture;
				gpu_data.material.material_texture_type = uses_specular_glossiness
					? EMaterialTextureType::kSpecularGlossiness : EMaterialTextureType::kMetallicRoughness;
			}
		}
	}

	IBuffer::Desc vertex_desc{};
	vertex_desc.size = sizeof(asset::LoadedMeshData::Vertex) * loaded_mesh.vertices.size();
	IBuffer* vertex_buffer = resources_.createBuffer(vertex_desc);
	ASSERT_MSG_RETURN(vertex_buffer, nullptr, "Failed to allocate static mesh vertices");

	IBuffer::Desc index_desc{};
	index_desc.size = sizeof(uint32_t) * loaded_mesh.indices.size();
	IBuffer* index_buffer = resources_.createBuffer(index_desc);
	if (!index_buffer)
	{
		resources_.releaseBuffer(*vertex_buffer);
		return nullptr;
	}
	vertex_buffer->upload(loaded_mesh.vertices.data(), vertex_desc.size);
	gpu_data.vertex_buffer = vertex_buffer;
	index_buffer->upload(loaded_mesh.indices.data(), index_desc.size);
	gpu_data.index_buffer = index_buffer;

	auto [inserted_it, inserted] = render_meshes_.emplace(mesh_cache_key, std::move(gpu_data));
	ASSERT(inserted);
	return &inserted_it->second;
}


RenderMeshCache::FileEntry RenderMeshCache::loadFile(const std::string& path)
{
	asset::LoadedModelData loaded_model = asset::loadModelFromGltf(path);

	std::vector<MaterialTextures> loaded_textures(loaded_model.textures.size());
	for (const asset::LoadedMaterialData& material : loaded_model.materials)
	{
		const int32_t base_color_index = material.base_color_texture_index;
		if (base_color_index >= 0 && static_cast<size_t>(base_color_index) < loaded_textures.size())
		{
			ITexture*& texture = loaded_textures[base_color_index].base_color;
			if (!texture)
			{
				texture = createTextureFromLoadedTextureData(resources_, loaded_model.textures[base_color_index], ETextureFormat::kRGBA8_Unorm_Srgb);
			}
		}
		const int32_t linear_texture_indices[] = {
			material.normal_texture_index, material.metallic_roughness_texture_index, material.specular_glossiness_texture_index
		};
		for (const int32_t index : linear_texture_indices)
		{
			if (index >= 0 && static_cast<size_t>(index) < loaded_textures.size())
			{
				ITexture*& texture = loaded_textures[index].linear;
				if (!texture)
				{
					texture = createTextureFromLoadedTextureData(resources_, loaded_model.textures[index], ETextureFormat::kRGBA8_Unorm);
				}
			}
		}
	}

	return { std::move(loaded_model.primitives), std::move(loaded_model.materials), std::move(loaded_textures) };
}

}  // namespace render
