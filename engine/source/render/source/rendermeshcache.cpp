#include "rendermeshcache.hpp"

#include "interface/gpuresourcemanager.h"

#include <engine/core/asset/modelloader.h>

#include <engine/core/utility/assert.h>
#include <engine/scene/actor.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>


namespace render {

struct SrgbMipLookup
{
	std::array<uint32_t, 256> linear{};
	std::array<uint8_t, 65536> encoded{};

	SrgbMipLookup()
	{
		for (uint32_t index = 0; index < linear.size(); ++index)
		{
			const double srgb = index / 255.0;
			const double value = srgb <= 0.04045 ? srgb / 12.92 : std::pow((srgb + 0.055) / 1.055, 2.4);
			linear[index] = static_cast<uint32_t>(std::lround(value * 65535.0));
		}
		for (uint32_t index = 0; index < encoded.size(); ++index)
		{
			const double value = index / 65535.0;
			const double srgb = value <= 0.0031308 ? value * 12.92 : 1.055 * std::pow(value, 1.0 / 2.4) - 0.055;
			encoded[index] = static_cast<uint8_t>(std::lround(srgb * 255.0));
		}
	}
};


static void appendMaterialMips(std::vector<uint8_t>& pixels, uint32_t width, uint32_t height, bool srgb)
{
	static const SrgbMipLookup lookup;
	size_t source_offset = 0;
	while (width > 1 || height > 1)
	{
		const uint32_t next_width = std::max(1u, width / 2);
		const uint32_t next_height = std::max(1u, height / 2);
		const size_t output_offset = pixels.size();
		pixels.resize(output_offset + static_cast<size_t>(next_width) * next_height * 4);
		for (uint32_t y = 0; y < next_height; ++y)
		{
			const uint32_t begin_y = y * height / next_height;
			const uint32_t end_y = (y + 1) * height / next_height;
			for (uint32_t x = 0; x < next_width; ++x)
			{
				const uint32_t begin_x = x * width / next_width;
				const uint32_t end_x = (x + 1) * width / next_width;
				const uint32_t count = (end_y - begin_y) * (end_x - begin_x);
				std::array<uint32_t, 4> sum{};
				for (uint32_t sample_y = begin_y; sample_y < end_y; ++sample_y)
				{
					for (uint32_t sample_x = begin_x; sample_x < end_x; ++sample_x)
					{
						const size_t source = source_offset + (static_cast<size_t>(sample_y) * width + sample_x) * 4;
						for (uint32_t channel = 0; channel < 4; ++channel)
						{
							const uint8_t sample = pixels[source + channel];
							sum[channel] += srgb && channel < 3 ? lookup.linear[sample] : sample;
						}
					}
				}

				const size_t destination = output_offset + (static_cast<size_t>(y) * next_width + x) * 4;
				for (uint32_t channel = 0; channel < 4; ++channel)
				{
					const uint32_t average = (sum[channel] + count / 2) / count;
					pixels[destination + channel] = srgb && channel < 3 ? lookup.encoded[average] : static_cast<uint8_t>(average);
				}
			}
		}
		source_offset = output_offset;
		width = next_width;
		height = next_height;
	}
}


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
	texture_desc.mipCount = std::bit_width(std::max(width, height));
	texture_desc.format = format;

	const size_t pixel_count = static_cast<size_t>(width) * height;
	std::vector<uint8_t> rgba_pixels(pixel_count * 4, 255);
	for (size_t i = 0; i < pixel_count; ++i)
	{
		const size_t src_base = static_cast<size_t>(i) * source_channels;
		const size_t dst_base = static_cast<size_t>(i) * 4ull;
		rgba_pixels[dst_base + 0] = loaded_texture.pixel_data[src_base + 0];
		rgba_pixels[dst_base + 1] = loaded_texture.pixel_data[src_base + 1];
		rgba_pixels[dst_base + 2] = loaded_texture.pixel_data[src_base + 2];
		rgba_pixels[dst_base + 3] = (source_channels == 4) ? loaded_texture.pixel_data[src_base + 3] : 255;
	}

	appendMaterialMips(rgba_pixels, width, height, format == ETextureFormat::kRGBA8_Unorm_Srgb);
	ASSERT_MSG_RETURN_NULL(rgba_pixels.size() <= std::numeric_limits<uint32_t>::max(), "Material mip chain exceeds the upload size limit");

	ITexture* texture = resources.createTexture(texture_desc);
	ASSERT_MSG_RETURN_NULL(texture != nullptr, "Failed to create material texture");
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
	gpu_data.emissive_texture = &default_white_texture_;
	gpu_data.occlusion_texture = &default_white_texture_;

	const std::vector<asset::LoadedMaterialData>& materials = file.materials;
	const std::vector<MaterialTextures>& textures = file.textures;
	if (primitive_it->material_index >= 0 && static_cast<uint32_t>(primitive_it->material_index) < materials.size())
	{
		const asset::LoadedMaterialData& material = materials[primitive_it->material_index];
		std::copy_n(material.base_color_factor, 4, gpu_data.material.base_color_factor);
		std::copy_n(material.emissive_factor, 3, gpu_data.material.emissive_factor);
		gpu_data.material.roughness_factor = material.roughness_factor;
		gpu_data.material.metallic_factor = material.metallic_factor;
		gpu_data.material.alpha_cutoff = material.alpha_cutoff;
		gpu_data.alpha_mode = material.alpha_mode;
		gpu_data.double_sided = material.double_sided;
		gpu_data.material.flags = (material.clamp_base_color_u ? kMaterialFlagClampBaseColorU : 0u)
			| (material.unlit ? kMaterialFlagUnlit : 0u);
		if (material.uses_specular_glossiness)
		{
			// The G-buffer root signature is full. Store the RGB factor in the upper three bytes of the flags.
			gpu_data.material.flags |= kMaterialFlagSpecularGlossiness;
			for (uint32_t channel = 0; channel < 3; ++channel)
			{
				const uint32_t factor = static_cast<uint32_t>(std::clamp(material.specular_factor[channel], 0.0f, 1.0f) * 255.0f + 0.5f);
				gpu_data.material.flags |= factor << (kMaterialSpecularFactorShift + channel * 8);
			}
		}
		if (material.base_color_texture_index >= 0 && static_cast<uint32_t>(material.base_color_texture_index) < textures.size())
		{
			ITexture* texture = textures[material.base_color_texture_index].srgb;
			if (texture != nullptr)
			{
				gpu_data.base_color_texture = texture;
			}
		}
		if (material.emissive_texture_index >= 0 && static_cast<size_t>(material.emissive_texture_index) < textures.size())
		{
			ITexture* texture = textures[material.emissive_texture_index].srgb;
			if (texture)
			{
				gpu_data.emissive_texture = texture;
			}
		}
		if (material.occlusion_texture_index >= 0 && static_cast<size_t>(material.occlusion_texture_index) < textures.size())
		{
			if (ITexture* texture = textures[material.occlusion_texture_index].linear)
			{
				gpu_data.occlusion_texture = texture;
				gpu_data.material.occlusion_strength = material.occlusion_strength;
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
		const bool uses_specular_glossiness = material.uses_specular_glossiness;
		const int32_t material_index = uses_specular_glossiness
			? material.specular_glossiness_texture_index : material.metallic_roughness_texture_index;
		if (material_index >= 0 && static_cast<size_t>(material_index) < textures.size())
		{
			const MaterialTextures& views = textures[material_index];
			ITexture* texture = uses_specular_glossiness ? views.srgb : views.linear;
			if (texture)
			{
				gpu_data.material_texture = texture;
				gpu_data.material.material_texture_type = uses_specular_glossiness
					? EMaterialTextureType::kSpecularGlossiness : EMaterialTextureType::kMetallicRoughness;
			}
		}
	}

	if (gpu_data.alpha_mode == asset::EAlphaMode::kBlend)
	{
		const float* first_position = loaded_mesh.vertices.front().position;
		math::Vector3 min_position = { first_position[0], first_position[1], first_position[2] };
		math::Vector3 max_position = min_position;
		for (const asset::LoadedMeshData::Vertex& vertex : loaded_mesh.vertices)
		{
			const math::Vector3 position = { vertex.position[0], vertex.position[1], vertex.position[2] };
			min_position = math::Vector3::min(min_position, position);
			max_position = math::Vector3::max(max_position, position);
		}
		gpu_data.bounds_center = (min_position + max_position) * 0.5f;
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
	asset::LoadedModelData loaded_model = asset::loadModel(path);

	std::vector<MaterialTextures> loaded_textures(loaded_model.textures.size());
	for (const asset::LoadedMaterialData& material : loaded_model.materials)
	{
		const int32_t srgb_texture_indices[] = {
			material.base_color_texture_index, material.emissive_texture_index, material.specular_glossiness_texture_index
		};
		for (const int32_t index : srgb_texture_indices)
		{
			if (index >= 0 && static_cast<size_t>(index) < loaded_textures.size())
			{
				ITexture*& texture = loaded_textures[index].srgb;
				if (!texture)
				{
					texture = createTextureFromLoadedTextureData(resources_, loaded_model.textures[index], ETextureFormat::kRGBA8_Unorm_Srgb);
				}
			}
		}
		const int32_t linear_texture_indices[] = {
			material.normal_texture_index, material.metallic_roughness_texture_index, material.occlusion_texture_index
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
