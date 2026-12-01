#include "rendermeshcache.hpp"
#include "modeluploadtimings.hpp"

#include "interface/gpuresourcemanager.h"
#include "interface/renderdevice.h"

#include <engine/core/asset/modelloader.h>
#include <engine/core/asset/texturemips.h>

#include <engine/core/utility/assert.h>
#include <engine/scene/actor.h>
#include <engine/scene/resourcemanager.h>

#include <algorithm>
#include <array>
#include <bit>
#include <limits>


namespace render {

static ITexture* createTextureFromLoadedTextureData(
	GpuResourceManager& resources,
	const asset::LoadedTextureData& loaded_texture,
	ETextureFormat format, ICommandList* commands)
{
	const bool srgb = format == ETextureFormat::kRGBA8_Unorm_Srgb;
	const std::vector<uint8_t>& prepared_mips = srgb ? loaded_texture.srgb_mips : loaded_texture.linear_mips;
	std::vector<uint8_t> fallback_mips;
	if (prepared_mips.empty())
	{
		ModelUploadTimer packing_timer(&ModelUploadTimings::pixel_packing_ms);
		fallback_mips = asset::packTexturePixels(loaded_texture);
		packing_timer.finish();
		if (fallback_mips.empty())
		{
			return nullptr;
		}

		const ModelUploadTimer mip_timer(&ModelUploadTimings::mip_generation_ms);
		asset::appendTextureMips(fallback_mips, static_cast<uint32_t>(loaded_texture.width), static_cast<uint32_t>(loaded_texture.height), srgb);
	}

	const std::vector<uint8_t>& pixels = prepared_mips.empty() ? fallback_mips : prepared_mips;
	ASSERT_MSG_RETURN_NULL(pixels.size() <= std::numeric_limits<uint32_t>::max(), "Material mip chain exceeds the upload size limit");

	ITexture::Desc texture_desc = {};
	texture_desc.width = static_cast<uint32_t>(loaded_texture.width);
	texture_desc.height = static_cast<uint32_t>(loaded_texture.height);
	texture_desc.depth = 1;
	texture_desc.mipCount = std::bit_width(std::max(texture_desc.width, texture_desc.height));
	texture_desc.format = format;

	ModelUploadTimer creation_timer(&ModelUploadTimings::texture_creation_ms);
	ITexture* texture = resources.createTexture(texture_desc);
	creation_timer.finish();
	ASSERT_MSG_RETURN_NULL(texture != nullptr, "Failed to create material texture");
	texture->uploadPixels(pixels.data(), static_cast<uint32_t>(pixels.size()), commands);
	return texture;
}


RenderMeshCache::RenderMeshCache(GpuResourceManager& resources, ITexture& default_white_texture)
	: resources_(resources)
	, default_white_texture_(default_white_texture)
{}


FenceValue RenderMeshCache::prepareModels(const scene::ResourceManager& scene_resources, IRenderDevice& render_device)
{
	scene::ResourceManager::LoadedModels models = scene_resources.takeLoadedModels();
	ICommandList* commands = nullptr;
	for (auto& [path, model] : models)
	{
		if (files_.contains(path) || model.primitives.empty())
		{
			continue;
		}
		if (!commands)
		{
			commands = &render_device.acquireCommandList(ECommandListType::kDirect, "Model texture upload batch");
		}
		files_.emplace(path, prepareFile(std::move(model), commands));
	}
	if (!commands)
	{
		return 0;
	}
	const ModelUploadTimer submit_timer(&ModelUploadTimings::texture_submit_ms);
	render_device.submitCommandList(*commands);
	return render_device.executeCommandLists(ECommandListType::kDirect);
}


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
		: files_.emplace(mesh.resource_path, prepareFile(asset::loadModel(mesh.resource_path), nullptr)).first->second;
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
	ModelUploadTimer creation_timer(&ModelUploadTimings::buffer_creation_ms);
	IBuffer* vertex_buffer = resources_.createBuffer(vertex_desc);
	ASSERT_MSG_RETURN(vertex_buffer, nullptr, "Failed to allocate static mesh vertices");

	IBuffer::Desc index_desc{};
	index_desc.size = sizeof(uint32_t) * loaded_mesh.indices.size();
	IBuffer* index_buffer = resources_.createBuffer(index_desc);
	creation_timer.finish();
	if (!index_buffer)
	{
		resources_.releaseBuffer(*vertex_buffer);
		return nullptr;
	}
	ModelUploadTimer upload_timer(&ModelUploadTimings::buffer_upload_ms);
	vertex_buffer->upload(loaded_mesh.vertices.data(), vertex_desc.size);
	gpu_data.vertex_buffer = vertex_buffer;
	index_buffer->upload(loaded_mesh.indices.data(), index_desc.size);
	upload_timer.finish();
	gpu_data.index_buffer = index_buffer;

	auto [inserted_it, inserted] = render_meshes_.emplace(mesh_cache_key, std::move(gpu_data));
	ASSERT(inserted);
	return &inserted_it->second;
}


RenderMeshCache::FileEntry RenderMeshCache::prepareFile(asset::LoadedModelData loaded_model, ICommandList* commands)
{
	const std::vector<asset::MaterialTextureUsage> usage = asset::getMaterialTextureUsage(loaded_model);
	std::vector<MaterialTextures> loaded_textures(loaded_model.textures.size());
	for (size_t index = 0; index < usage.size(); ++index)
	{
		const asset::LoadedTextureData& texture = loaded_model.textures[index];
		if (usage[index].srgb)
		{
			loaded_textures[index].srgb = createTextureFromLoadedTextureData(resources_, texture, ETextureFormat::kRGBA8_Unorm_Srgb, commands);
		}
		if (usage[index].linear)
		{
			loaded_textures[index].linear = createTextureFromLoadedTextureData(resources_, texture, ETextureFormat::kRGBA8_Unorm, commands);
		}
	}

	return { std::move(loaded_model.primitives), std::move(loaded_model.materials), std::move(loaded_textures) };
}

}  // namespace render
