#include "engine/core/asset/gltfloader.h"
#include "engine/core/utility/assert.h"
#include "engine/core/utility/utility.h"

#include <engine/math/transform.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <utility>

#pragma warning(push)
#pragma warning(disable: 4996)
#define TINYGLTF3_IMPLEMENTATION
#define TINYGLTF3_ENABLE_FS
#define TINYGLTF3_ENABLE_STB_IMAGE
#include "..\..\..\third_party\tinygltf\source\tiny_gltf_v3.h"
#define STB_IMAGE_IMPLEMENTATION
#include "../../../third_party/tinygltf/source/stb_image.h"
#pragma warning(pop)


namespace asset {

static const tg3_accessor* findAttributeAccessor(
    const tinygltf3::Model& model,
    const tg3_primitive& primitive,
    const char* attribute_name)
{
    for (uint32_t i = 0; i < primitive.attributes_count; ++i)
    {
        if (tg3_str_equals_cstr(primitive.attributes[i].key, attribute_name) != 0)
        {
            const int32_t accessor_index = primitive.attributes[i].value;
            if (accessor_index >= 0 && static_cast<uint32_t>(accessor_index) < model->accessors_count)
            {
                return &model->accessors[accessor_index];
            }
            return nullptr;
        }
    }

    return nullptr;
}


static bool sampleBaseColorTexture(
    const tinygltf3::Model& model,
    const tg3_primitive& primitive,
    float u,
    float v,
    float out_color[4])
{
    if (primitive.material < 0 || static_cast<uint32_t>(primitive.material) >= model->materials_count)
    {
        return false;
    }

    const tg3_material& material = model->materials[primitive.material];
    const tg3_texture_info& base_color_texture_info = material.pbr_metallic_roughness.base_color_texture;
    if (base_color_texture_info.index < 0 || static_cast<uint32_t>(base_color_texture_info.index) >= model->textures_count)
    {
        return false;
    }

    const tg3_texture& texture = model->textures[base_color_texture_info.index];
    if (texture.source < 0 || static_cast<uint32_t>(texture.source) >= model->images_count)
    {
        return false;
    }

    const tg3_image& image = model->images[texture.source];
    if (image.image.data == nullptr || image.width <= 0 || image.height <= 0 || image.component < 3)
    {
        return false;
    }

    u = u - std::floor(u);
    v = v - std::floor(v);
    const int32_t x = static_cast<int32_t>(u * static_cast<float>(image.width - 1));
    const int32_t y = static_cast<int32_t>((1.0f - v) * static_cast<float>(image.height - 1));
    const int32_t pixel_index = (y * image.width + x) * image.component;

    const uint8_t* pixels = image.image.data;
    out_color[0] = static_cast<float>(pixels[pixel_index + 0]) / 255.0f;
    out_color[1] = static_cast<float>(pixels[pixel_index + 1]) / 255.0f;
    out_color[2] = static_cast<float>(pixels[pixel_index + 2]) / 255.0f;
    out_color[3] = (image.component >= 4) ? static_cast<float>(pixels[pixel_index + 3]) / 255.0f : 1.0f;
    return true;
}

static const uint8_t* resolveAccessorData(const tinygltf3::Model& model, const tg3_accessor& accessor)
{
    if (accessor.buffer_view < 0 || static_cast<uint32_t>(accessor.buffer_view) >= model->buffer_views_count)
    {
        return nullptr;
    }

    const tg3_buffer_view& buffer_view = model->buffer_views[accessor.buffer_view];
    if (buffer_view.buffer < 0 || static_cast<uint32_t>(buffer_view.buffer) >= model->buffers_count)
    {
        return nullptr;
    }

    const tg3_buffer& buffer = model->buffers[buffer_view.buffer];
    return buffer.data.data + buffer_view.byte_offset + accessor.byte_offset;
}


struct VertexAttributeData
{
    const uint8_t* data = nullptr;
    size_t stride = 0;
    int32_t component_type = TG3_COMPONENT_TYPE_FLOAT;
};


static VertexAttributeData resolveVertexAttribute(const tinygltf3::Model& model, const tg3_accessor* accessor,
    int32_t type, uint64_t vertex_count)
{
    if (!accessor || accessor->type != type || accessor->count != vertex_count)
    {
        return {};
    }
    const uint8_t* data = resolveAccessorData(model, *accessor);
    if (!data)
    {
        return {};
    }
    const int32_t stride = tg3_accessor_byte_stride(accessor, &model->buffer_views[accessor->buffer_view]);
    if (stride <= 0)
    {
        return {};
    }
    return { data, static_cast<size_t>(stride), accessor->component_type };
}


static void readTexcoord(const VertexAttributeData& attribute, uint64_t vertex_index, float (&texcoord)[2])
{
    if (!attribute.data)
    {
        return;
    }
    const uint8_t* source = attribute.data + attribute.stride * vertex_index;
    switch (attribute.component_type)
    {
    case TG3_COMPONENT_TYPE_FLOAT:
        std::memcpy(texcoord, source, sizeof(texcoord));
        break;
    case TG3_COMPONENT_TYPE_UNSIGNED_BYTE:
        texcoord[0] = static_cast<float>(source[0]) / 255.0f;
        texcoord[1] = static_cast<float>(source[1]) / 255.0f;
        break;
    case TG3_COMPONENT_TYPE_UNSIGNED_SHORT:
    {
        uint16_t values[2];
        std::memcpy(values, source, sizeof(values));
        texcoord[0] = static_cast<float>(values[0]) / 65535.0f;
        texcoord[1] = static_cast<float>(values[1]) / 65535.0f;
        break;
    }
    }
}


static void readVertexColor(const VertexAttributeData& attribute, uint64_t vertex_index, uint32_t component_count, float (&color)[4])
{
	color[0] = color[1] = color[2] = color[3] = 1.0f;
	if (!attribute.data)
	{
		return;
	}

	const uint8_t* source = attribute.data + attribute.stride * vertex_index;
	switch (attribute.component_type)
	{
	case TG3_COMPONENT_TYPE_FLOAT:
		std::memcpy(color, source, component_count * sizeof(float));
		break;
	case TG3_COMPONENT_TYPE_UNSIGNED_BYTE:
		for (uint32_t component = 0; component < component_count; ++component)
		{
			color[component] = static_cast<float>(source[component]) / 255.0f;
		}
		break;
	case TG3_COMPONENT_TYPE_UNSIGNED_SHORT:
		for (uint32_t component = 0; component < component_count; ++component)
		{
			uint16_t value = 0;
			std::memcpy(&value, source + component * sizeof(value), sizeof(value));
			color[component] = static_cast<float>(value) / 65535.0f;
		}
		break;
	}
}


static const tg3_value* findObjectValue(const tg3_value& object, const char* key)
{
	for (uint32_t index = 0; index < object.object_count; ++index)
	{
		if (tg3_str_equals_cstr(object.object_data[index].key, key) != 0)
		{
			return &object.object_data[index].value;
		}
	}
	return nullptr;
}


static const tg3_value* findExtension(const tg3_extras_ext& extensions, const char* name)
{
	for (uint32_t index = 0; index < extensions.extensions_count; ++index)
	{
		const tg3_extension& extension = extensions.extensions[index];
		if (tg3_str_equals_cstr(extension.name, name))
		{
			return &extension.value;
		}
	}
	return nullptr;
}


struct TextureTransform
{
	math::Vector2 offset{};
	math::Vector2 scale{ 1.0f, 1.0f };
	float sin_rotation = 0.0f;
	float cos_rotation = 1.0f;
	bool enabled = false;
};


static float readTextureTransformNumber(const tg3_value* value, float fallback)
{
	if (!value || (value->type != TG3_VALUE_REAL && value->type != TG3_VALUE_INT))
	{
		return fallback;
	}
	const float number = value->type == TG3_VALUE_REAL ? static_cast<float>(value->real_val) : static_cast<float>(value->int_val);
	return std::isfinite(number) ? number : fallback;
}


static math::Vector2 readTextureTransformVector(const tg3_value& transform, const char* name, const math::Vector2& fallback)
{
	const tg3_value* array = findObjectValue(transform, name);
	if (!array || array->type != TG3_VALUE_ARRAY || array->array_count != 2)
	{
		return fallback;
	}
	return { readTextureTransformNumber(&array->array_data[0], fallback.x),
		readTextureTransformNumber(&array->array_data[1], fallback.y) };
}


static TextureTransform readTextureTransform(const tg3_value& extension, int32_t& texcoord_index)
{
	const tg3_value* texcoord = findObjectValue(extension, "texCoord");
	if (texcoord && texcoord->type == TG3_VALUE_INT && texcoord->int_val >= 0 && texcoord->int_val <= std::numeric_limits<int32_t>::max())
	{
		texcoord_index = static_cast<int32_t>(texcoord->int_val);
	}
	const float rotation = readTextureTransformNumber(findObjectValue(extension, "rotation"), 0.0f);
	return { readTextureTransformVector(extension, "offset", {}), readTextureTransformVector(extension, "scale", { 1.0f, 1.0f }),
		std::sin(rotation), std::cos(rotation), true };
}


static const tg3_accessor* findTextureTexcoord(const tinygltf3::Model& model, const tg3_primitive& primitive, int32_t texcoord_index,
	const tg3_extras_ext& extensions, TextureTransform& transform)
{
	if (const tg3_value* extension = findExtension(extensions, "KHR_texture_transform"))
	{
		transform = readTextureTransform(*extension, texcoord_index);
	}
	const std::string attribute_name = "TEXCOORD_" + std::to_string(texcoord_index);
	return findAttributeAccessor(model, primitive, attribute_name.c_str());
}


static void readTransformedTexcoord(const VertexAttributeData& attribute, uint64_t vertex_index, const TextureTransform& transform,
	float (&texcoord)[2])
{
	readTexcoord(attribute, vertex_index, texcoord);
	if (transform.enabled)
	{
		const float u = texcoord[0] * transform.scale.x;
		const float v = texcoord[1] * transform.scale.y;
		texcoord[0] = transform.offset.x + transform.cos_rotation * u - transform.sin_rotation * v;
		texcoord[1] = transform.offset.y + transform.sin_rotation * u + transform.cos_rotation * v;
	}
}


static LoadedMeshData loadPrimitiveFromModel(const tinygltf3::Model& model, const tg3_primitive& primitive)
{
    ASSERT_MSG_RETURN(primitive.mode == TG3_MODE_TRIANGLES, LoadedMeshData{}, "Only triangle lists are supported");

    const tg3_accessor* position_accessor = findAttributeAccessor(model, primitive, "POSITION");
    ASSERT_MSG_RETURN(position_accessor != nullptr, LoadedMeshData{}, "Missing POSITION accessor in glTF primitive");
    ASSERT_MSG_RETURN(position_accessor->component_type == TG3_COMPONENT_TYPE_FLOAT && position_accessor->type == TG3_TYPE_VEC3,
        LoadedMeshData{}, "POSITION accessor must be float3");

    const tg3_accessor* texcoord_accessor = findAttributeAccessor(model, primitive, "TEXCOORD_0");
    TextureTransform base_color_transform;
    TextureTransform normal_transform;
    TextureTransform occlusion_transform;
    const tg3_accessor* occlusion_texcoord_accessor = nullptr;
    const tg3_accessor* normal_texcoord_accessor = nullptr;
    const tg3_accessor* metallic_roughness_texcoord_accessor = nullptr;
    const tg3_accessor* emissive_texcoord_accessor = nullptr;
    if (primitive.material >= 0 && static_cast<uint32_t>(primitive.material) < model->materials_count)
    {
        const tg3_material& material = model->materials[primitive.material];
        const tg3_texture_info& base_color_texture = material.pbr_metallic_roughness.base_color_texture;
        if (base_color_texture.index >= 0)
        {
            texcoord_accessor = findTextureTexcoord(model, primitive, base_color_texture.tex_coord, base_color_texture.ext, base_color_transform);
        }
        const tg3_occlusion_texture_info& occlusion_texture = material.occlusion_texture;
        if (occlusion_texture.index >= 0)
        {
            occlusion_texcoord_accessor = findTextureTexcoord(
                model, primitive, occlusion_texture.tex_coord, occlusion_texture.ext, occlusion_transform);
        }

        if (material.emissive_texture.index >= 0)
        {
            const std::string attribute_name = "TEXCOORD_" + std::to_string(material.emissive_texture.tex_coord);
            emissive_texcoord_accessor = findAttributeAccessor(model, primitive, attribute_name.c_str());
        }

        const tg3_normal_texture_info& normal_texture = material.normal_texture;
        if (normal_texture.index >= 0)
        {
            normal_texcoord_accessor = findTextureTexcoord(model, primitive, normal_texture.tex_coord, normal_texture.ext, normal_transform);
        }

        const tg3_texture_info& metallic_roughness_texture = material.pbr_metallic_roughness.metallic_roughness_texture;
        if (metallic_roughness_texture.index >= 0)
        {
            const std::string attribute_name = "TEXCOORD_" + std::to_string(metallic_roughness_texture.tex_coord);
            metallic_roughness_texcoord_accessor = findAttributeAccessor(model, primitive, attribute_name.c_str());
        }
        const tg3_value* legacy = findExtension(material.ext, "KHR_materials_pbrSpecularGlossiness");
        const tg3_value* legacy_texture = legacy ? findObjectValue(*legacy, "specularGlossinessTexture") : nullptr;
        if (legacy_texture)
        {
            const tg3_value* uv_set = findObjectValue(*legacy_texture, "texCoord");
            const int64_t texcoord_index = uv_set && uv_set->type == TG3_VALUE_INT ? uv_set->int_val : 0;
            const std::string attribute_name = "TEXCOORD_" + std::to_string(texcoord_index);
            metallic_roughness_texcoord_accessor = findAttributeAccessor(model, primitive, attribute_name.c_str());
        }
    }

    const uint8_t* position_data = resolveAccessorData(model, *position_accessor);
    ASSERT_MSG_RETURN(position_data != nullptr, LoadedMeshData{}, "Failed to resolve POSITION data in glTF primitive");

    const int32_t position_stride = tg3_accessor_byte_stride(position_accessor,
        &model->buffer_views[position_accessor->buffer_view]);
    const VertexAttributeData texcoord = resolveVertexAttribute(model, texcoord_accessor, TG3_TYPE_VEC2, position_accessor->count);
    const VertexAttributeData normal_texcoord = resolveVertexAttribute(model, normal_texcoord_accessor, TG3_TYPE_VEC2, position_accessor->count);
    const VertexAttributeData metallic_roughness_texcoord = resolveVertexAttribute(
        model, metallic_roughness_texcoord_accessor, TG3_TYPE_VEC2, position_accessor->count);
    const VertexAttributeData emissive_texcoord = resolveVertexAttribute(model, emissive_texcoord_accessor, TG3_TYPE_VEC2, position_accessor->count);
    const VertexAttributeData occlusion_texcoord = resolveVertexAttribute(
        model, occlusion_texcoord_accessor, TG3_TYPE_VEC2, position_accessor->count);
    const VertexAttributeData normal = resolveVertexAttribute(
        model, findAttributeAccessor(model, primitive, "NORMAL"), TG3_TYPE_VEC3, position_accessor->count);
    const VertexAttributeData tangent = resolveVertexAttribute(
        model, findAttributeAccessor(model, primitive, "TANGENT"), TG3_TYPE_VEC4, position_accessor->count);

    const tg3_accessor* color_accessor = findAttributeAccessor(model, primitive, "COLOR_0");
    VertexAttributeData color;
    uint32_t color_component_count = 0;
    if (color_accessor && (color_accessor->type == TG3_TYPE_VEC3 || color_accessor->type == TG3_TYPE_VEC4)
        && (color_accessor->component_type == TG3_COMPONENT_TYPE_FLOAT || color_accessor->normalized))
    {
        color = resolveVertexAttribute(model, color_accessor, color_accessor->type, position_accessor->count);
        color_component_count = color_accessor->type == TG3_TYPE_VEC3 ? 3u : 4u;
    }

    LoadedMeshData loaded_mesh{};
    loaded_mesh.vertices.resize(static_cast<size_t>(position_accessor->count));

    for (uint64_t i = 0; i < position_accessor->count; ++i)
    {
        const float* src_position = reinterpret_cast<const float*>(position_data + static_cast<size_t>(position_stride) * i);
        LoadedMeshData::Vertex& dst_vertex = loaded_mesh.vertices[static_cast<size_t>(i)];
        dst_vertex.position[0] = src_position[0];
        dst_vertex.position[1] = src_position[1];
        dst_vertex.position[2] = -src_position[2];

        readTransformedTexcoord(texcoord, i, base_color_transform, dst_vertex.texcoord);
        readTransformedTexcoord(normal_texcoord, i, normal_transform, dst_vertex.normal_texcoord);
        readTransformedTexcoord(occlusion_texcoord, i, occlusion_transform, dst_vertex.occlusion_texcoord);
        readTexcoord(metallic_roughness_texcoord, i, dst_vertex.metallic_roughness_texcoord);
        readTexcoord(emissive_texcoord, i, dst_vertex.emissive_texcoord);
        if (normal.data && normal.component_type == TG3_COMPONENT_TYPE_FLOAT)
        {
            std::memcpy(dst_vertex.normal, normal.data + normal.stride * i, sizeof(dst_vertex.normal));
            dst_vertex.normal[2] = -dst_vertex.normal[2];
            if (normal_texcoord.data && tangent.data && tangent.component_type == TG3_COMPONENT_TYPE_FLOAT)
            {
                std::memcpy(dst_vertex.tangent, tangent.data + tangent.stride * i, sizeof(dst_vertex.tangent));
                dst_vertex.tangent[2] = -dst_vertex.tangent[2];
                // Reflecting Z flips the handedness of the tangent basis.
                dst_vertex.tangent[3] = -dst_vertex.tangent[3];
            }
        }

        readVertexColor(color, i, color_component_count, dst_vertex.color);
    }

    if (primitive.indices >= 0)
    {
        const tg3_accessor& index_accessor = model->accessors[primitive.indices];
        const uint8_t* index_data = resolveAccessorData(model, index_accessor);
        ASSERT_MSG_RETURN(index_data != nullptr, LoadedMeshData{}, "Failed to resolve index data in glTF primitive");

        const int32_t index_stride = tg3_accessor_byte_stride(&index_accessor, &model->buffer_views[index_accessor.buffer_view]);
        loaded_mesh.indices.resize(static_cast<size_t>(index_accessor.count));

        for (uint64_t i = 0; i < index_accessor.count; ++i)
        {
            const uint8_t* src_index = index_data + static_cast<size_t>(index_stride) * i;
            switch (index_accessor.component_type)
            {
            case TG3_COMPONENT_TYPE_UNSIGNED_SHORT:
                loaded_mesh.indices[static_cast<size_t>(i)] = *reinterpret_cast<const uint16_t*>(src_index);
                break;
            case TG3_COMPONENT_TYPE_UNSIGNED_INT:
                loaded_mesh.indices[static_cast<size_t>(i)] = *reinterpret_cast<const uint32_t*>(src_index);
                break;
            case TG3_COMPONENT_TYPE_UNSIGNED_BYTE:
                loaded_mesh.indices[static_cast<size_t>(i)] = *reinterpret_cast<const uint8_t*>(src_index);
                break;
            default:
                ASSERT_FAIL("Unsupported index component type in glTF primitive");
                return LoadedMeshData{};
            }
        }
    }
    else
    {
        loaded_mesh.indices.resize(loaded_mesh.vertices.size());
        for (uint32_t i = 0; i < static_cast<uint32_t>(loaded_mesh.vertices.size()); ++i)
        {
            loaded_mesh.indices[i] = i;
        }
    }

    ASSERT_MSG_RETURN(loaded_mesh.indices.size() % 3 == 0, LoadedMeshData{}, "Triangle list index count must be divisible by three");
    // Reflecting Z changes handedness, so reverse the triangle winding to preserve front faces.
    for (size_t index = 0; index < loaded_mesh.indices.size(); index += 3)
    {
        std::swap(loaded_mesh.indices[index + 1], loaded_mesh.indices[index + 2]);
    }

    return loaded_mesh;
}


static bool parseModelFromFile(const std::string& file_path, tinygltf3::Model& out_model)
{
    tinygltf3::ErrorStack errors;
    const tg3_error_code parse_result = tinygltf3::parse_file(out_model, errors, file_path.c_str());
    ASSERT_MSG_RETURN(parse_result == TG3_OK, false, "Failed to parse glTF file: %s", file_path.c_str());
    ASSERT_MSG_RETURN(out_model->meshes_count != 0, false, "No meshes found in glTF file");
    return true;
}


LoadedMeshData loadStaticMeshFromGltf(const std::string& file_path)
{
 tinygltf3::Model model;
    ASSERT_MSG_RETURN(parseModelFromFile(file_path, model), LoadedMeshData{}, "Failed to parse glTF model");

    const tg3_mesh& mesh = model->meshes[0];
    ASSERT_MSG_RETURN(mesh.primitives_count != 0, LoadedMeshData{}, "No primitives found in glTF mesh");
    return loadPrimitiveFromModel(model, mesh.primitives[0]);
}


LoadedMeshData loadStaticMeshPrimitiveFromGltf(const std::string& file_path, uint32_t mesh_index, uint32_t primitive_index)
{
    tinygltf3::Model model;
    ASSERT_MSG_RETURN(parseModelFromFile(file_path, model), LoadedMeshData{}, "Failed to parse glTF model");
    ASSERT_MSG_RETURN(mesh_index < model->meshes_count, LoadedMeshData{}, "Mesh index out of range for glTF file");

    const tg3_mesh& mesh = model->meshes[mesh_index];
    ASSERT_MSG_RETURN(primitive_index < mesh.primitives_count, LoadedMeshData{}, "Primitive index out of range for glTF mesh");
    return loadPrimitiveFromModel(model, mesh.primitives[primitive_index]);
}


static void applySpecularGlossinessFallback(const tg3_material& material, uint32_t texture_count, LoadedMaterialData& result)
{
	const tg3_value* legacy = findExtension(material.ext, "KHR_materials_pbrSpecularGlossiness");
	if (!legacy)
	{
		return;
	}

	result.uses_specular_glossiness = true;
	result.metallic_factor = 0.0f;
	result.metallic_roughness_texture_index = -1;
	result.roughness_factor = 0.0f;
	const tg3_value* specular_glossiness = findObjectValue(*legacy, "specularGlossinessTexture");
	const tg3_value* specular_index = specular_glossiness ? findObjectValue(*specular_glossiness, "index") : nullptr;
	if (specular_index && specular_index->type == TG3_VALUE_INT && specular_index->int_val >= 0 && specular_index->int_val < texture_count)
	{
		result.specular_glossiness_texture_index = static_cast<int32_t>(specular_index->int_val);
	}
	const tg3_value* texture = findObjectValue(*legacy, "diffuseTexture");
	if (texture)
	{
		const tg3_value* texture_index = findObjectValue(*texture, "index");
		if (texture_index && texture_index->type == TG3_VALUE_INT && texture_index->int_val >= 0 &&
			texture_index->int_val < texture_count)
		{
			result.base_color_texture_index = static_cast<int32_t>(texture_index->int_val);
		}
	}

	const tg3_value* factor = findObjectValue(*legacy, "diffuseFactor");
	if (factor && factor->array_count == 4)
	{
		for (uint32_t channel = 0; channel < 4; ++channel)
		{
			const tg3_value& value = factor->array_data[channel];
			if (value.type == TG3_VALUE_INT || value.type == TG3_VALUE_REAL)
			{
				result.base_color_factor[channel] = value.type == TG3_VALUE_INT
					? static_cast<float>(value.int_val) : static_cast<float>(value.real_val);
			}
		}
	}
	// Approximate legacy textured blend materials with fully opaque factors as cutouts.
	if (tg3_str_equals_cstr(material.alpha_mode, "BLEND") && material.double_sided &&
		result.base_color_texture_index >= 0 && result.base_color_factor[3] == 1.0f)
	{
		result.alpha_mode = EAlphaMode::kMask;
		result.alpha_cutoff = 0.5f;
	}

	const tg3_value* specular_factor = findObjectValue(*legacy, "specularFactor");
	if (specular_factor && specular_factor->array_count == 3)
	{
		for (uint32_t channel = 0; channel < 3; ++channel)
		{
			const tg3_value& value = specular_factor->array_data[channel];
			if (value.type == TG3_VALUE_INT || value.type == TG3_VALUE_REAL)
			{
				result.specular_factor[channel] = value.type == TG3_VALUE_INT
					? static_cast<float>(value.int_val) : static_cast<float>(value.real_val);
			}
		}
	}

	const tg3_value* glossiness = findObjectValue(*legacy, "glossinessFactor");
	if (glossiness && (glossiness->type == TG3_VALUE_INT || glossiness->type == TG3_VALUE_REAL))
	{
		const float value = glossiness->type == TG3_VALUE_INT
			? static_cast<float>(glossiness->int_val) : static_cast<float>(glossiness->real_val);
		result.roughness_factor = 1.0f - value;
	}
}


static void fillTexturesAndMaterials(const tinygltf3::Model& model, LoadedModelData& loaded_model, const std::string& file_path,
	bool assert_on_texture_error = true)
{
	loaded_model.textures.reserve(model->textures_count);
	for (uint32_t texture_index = 0; texture_index < model->textures_count; ++texture_index)
	{
		const tg3_texture& texture = model->textures[texture_index];
		LoadedTextureData texture_data{};
		texture_data.texture_index = texture_index;
		texture_data.image_index = texture.source;
		texture_data.name = texture.name.data ? texture.name.data : "";

		if (texture.source >= 0 && static_cast<uint32_t>(texture.source) < model->images_count)
		{
			const tg3_image& image = model->images[texture.source];
			texture_data.uri = image.uri.data ? image.uri.data : "";
			// The v3 parser exposes image metadata but does not decode image payloads.
			int width = 0, height = 0, channels = 0;
			stbi_uc* pixels = nullptr;
			if (image.buffer_view >= 0 && static_cast<uint32_t>(image.buffer_view) < model->buffer_views_count)
			{
				const auto& view = model->buffer_views[image.buffer_view];
				if (view.buffer >= 0 && static_cast<uint32_t>(view.buffer) < model->buffers_count)
				{
					const auto& buffer = model->buffers[view.buffer].data;
					if (buffer.data && view.byte_offset <= buffer.count && view.byte_length <= buffer.count - view.byte_offset &&
						view.byte_length <= static_cast<uint64_t>(std::numeric_limits<int>::max()))
					{
						pixels = stbi_load_from_memory(buffer.data + view.byte_offset, static_cast<int>(view.byte_length),
							&width, &height, &channels, STBI_rgb_alpha);
					}
				}
			}
			else if (!texture_data.uri.empty() && texture_data.uri.find(":") == std::string::npos)
			{
				const std::filesystem::path asset_path(utility::translateStringToWString(file_path));
				const std::filesystem::path image_path = asset_path.parent_path() / utility::translateStringToWString(texture_data.uri);
				std::FILE* file = nullptr;
				if (_wfopen_s(&file, image_path.c_str(), L"rb") == 0)
				{
					pixels = stbi_load_from_file(file, &width, &height, &channels, STBI_rgb_alpha);
					std::fclose(file);
				}
			}
			if (pixels)
			{
				texture_data.width = width;
				texture_data.height = height;
				texture_data.component_count = 4;
				texture_data.pixel_data.assign(pixels, pixels + static_cast<size_t>(width) * height * 4);
				stbi_image_free(pixels);
			}
			else if (assert_on_texture_error)
			{
				ASSERT_MSG(false, "Failed to decode glTF texture %u from %s", texture_index, file_path.c_str());
			}
		}

		loaded_model.textures.push_back(std::move(texture_data));
	}

	loaded_model.materials.reserve(model->materials_count);
	for (uint32_t material_index = 0; material_index < model->materials_count; ++material_index)
	{
		const tg3_material& material = model->materials[material_index];
		LoadedMaterialData material_data{};
		material_data.material_index = material_index;
		material_data.name = material.name.data ? material.name.data : "";
		material_data.base_color_texture_index = material.pbr_metallic_roughness.base_color_texture.index;
		material_data.emissive_texture_index = material.emissive_texture.index;
		material_data.occlusion_texture_index = material.occlusion_texture.index;
		material_data.occlusion_strength = static_cast<float>(material.occlusion_texture.strength);
		for (uint32_t channel = 0; channel < 3; ++channel)
		{
			material_data.emissive_factor[channel] = static_cast<float>(material.emissive_factor[channel]);
		}
		material_data.normal_texture_index = material.normal_texture.index;
		material_data.metallic_roughness_texture_index = material.pbr_metallic_roughness.metallic_roughness_texture.index;
		material_data.normal_scale = static_cast<float>(material.normal_texture.scale);
		material_data.roughness_factor = static_cast<float>(material.pbr_metallic_roughness.roughness_factor);
		material_data.metallic_factor = static_cast<float>(material.pbr_metallic_roughness.metallic_factor);
		material_data.base_color_factor[0] = static_cast<float>(material.pbr_metallic_roughness.base_color_factor[0]);
		material_data.base_color_factor[1] = static_cast<float>(material.pbr_metallic_roughness.base_color_factor[1]);
		material_data.base_color_factor[2] = static_cast<float>(material.pbr_metallic_roughness.base_color_factor[2]);
		material_data.base_color_factor[3] = static_cast<float>(material.pbr_metallic_roughness.base_color_factor[3]);
		material_data.double_sided = material.double_sided;
		material_data.unlit = findExtension(material.ext, "KHR_materials_unlit") != nullptr;
		if (tg3_str_equals_cstr(material.alpha_mode, "MASK"))
		{
			material_data.alpha_mode = EAlphaMode::kMask;
			material_data.alpha_cutoff = static_cast<float>(material.alpha_cutoff);
		}
		else if (tg3_str_equals_cstr(material.alpha_mode, "BLEND"))
		{
			material_data.alpha_mode = EAlphaMode::kBlend;
		}
		applySpecularGlossinessFallback(material, model->textures_count, material_data);
		const int32_t texture_index = material_data.base_color_texture_index;
		if (texture_index >= 0 && static_cast<uint32_t>(texture_index) < model->textures_count)
		{
			const int32_t sampler_index = model->textures[texture_index].sampler;
			if (sampler_index >= 0 && static_cast<uint32_t>(sampler_index) < model->samplers_count)
			{
				material_data.clamp_base_color_u = model->samplers[sampler_index].wrap_s == TG3_TEXTURE_WRAP_CLAMP_TO_EDGE;
			}
		}
		loaded_model.materials.push_back(std::move(material_data));
	}
}


static int32_t readMaterialFile(uint8_t** out_data, uint64_t* out_size, const char* utf8_path, uint32_t path_length, void*)
{
	const std::filesystem::path path(utility::translateStringToWString(std::string_view(utf8_path, path_length)));
	std::ifstream file(path, std::ios::binary | std::ios::ate);
	const std::streamoff size = file.tellg();
	if (size <= 0 || size > std::numeric_limits<int>::max())
	{
		return 0;
	}
	uint8_t* data = static_cast<uint8_t*>(std::malloc(static_cast<size_t>(size)));
	file.seekg(0);
	if (!data || !file.read(reinterpret_cast<char*>(data), size))
	{
		std::free(data);
		return 0;
	}
	*out_data = data;
	*out_size = static_cast<uint64_t>(size);
	return 1;
}


LoadedModelData loadMaterialsFromGltf(const std::string& file_path)
{
	tg3_parse_options options;
	tg3_parse_options_init(&options);
	options.fs.read_file = readMaterialFile;
	tinygltf3::Model model;
	tinygltf3::ErrorStack errors;
	if (tinygltf3::parse_file(model, errors, file_path.c_str(), &options) != TG3_OK)
	{
		return {};
	}

	LoadedModelData loaded_model;
	fillTexturesAndMaterials(model, loaded_model, file_path, false);
	return loaded_model;
}


static math::Matrix4x4 translateNodeToMatrix(const tg3_node& node)
{
	math::Matrix4x4 matrix;
	if (node.has_matrix)
	{
		for (uint32_t column = 0; column < 4; ++column)
		{
			for (uint32_t row = 0; row < 4; ++row)
			{
				matrix.at(row, column) = static_cast<float>(node.matrix[column * 4 + row]);
			}
		}
	}
	else
	{
		const math::Transform transform(
			{ static_cast<float>(node.translation[0]), static_cast<float>(node.translation[1]), static_cast<float>(node.translation[2]) },
			{ static_cast<float>(node.rotation[0]), static_cast<float>(node.rotation[1]), static_cast<float>(node.rotation[2]), static_cast<float>(node.rotation[3]) },
			{ static_cast<float>(node.scale[0]), static_cast<float>(node.scale[1]), static_cast<float>(node.scale[2]) });
		matrix = transform.toMatrix4x4();
	}

	// Mesh vertices are already reflected across Z during import.
	math::Matrix4x4 reflect_z = math::Matrix4x4::identity();
	reflect_z.at(2, 2) = -1.0f;
	return reflect_z * matrix * reflect_z;
}


static void collectMeshInstances(const tg3_model& model, LoadedModelData& loaded_model)
{
	if (model.scenes_count == 0)
	{
		return;
	}

	const uint32_t scene_index = model.default_scene < 0 ? 0 : static_cast<uint32_t>(model.default_scene);
	ASSERT_MSG_RETURN_VOID(scene_index < model.scenes_count, "Invalid glTF default scene index");

	struct PendingNode
	{
		int32_t index;
		math::Matrix4x4 parent_transform;
		uint32_t parent_index;
	};

	const tg3_scene& scene = model.scenes[scene_index];
	std::vector<PendingNode> pending;
	std::vector<uint8_t> visited(model.nodes_count, 0);
	for (uint32_t root = 0; root < scene.nodes_count; ++root)
	{
		pending.push_back({ scene.nodes[root], math::Matrix4x4::identity(), ModelNode::kNoParent });
	}
	while (!pending.empty())
	{
		const PendingNode entry = pending.back();
		pending.pop_back();
		if (entry.index < 0 || static_cast<uint32_t>(entry.index) >= model.nodes_count || visited[entry.index])
		{
			continue;
		}

		visited[entry.index] = 1;
		const tg3_node& node = model.nodes[entry.index];
		const math::Matrix4x4 local_transform = translateNodeToMatrix(node);
		const math::Matrix4x4 transform = entry.parent_transform * local_transform;
		const uint32_t node_index = static_cast<uint32_t>(loaded_model.nodes.size());
		ModelNode& imported_node = loaded_model.nodes.emplace_back();
		if (node.name.data)
		{
			imported_node.name.assign(node.name.data, node.name.len);
		}
		imported_node.parent_index = entry.parent_index;
		imported_node.local_transform = local_transform;
		if (entry.parent_index != ModelNode::kNoParent)
		{
			loaded_model.nodes[entry.parent_index].children.push_back(node_index);
		}
		if (node.mesh >= 0 && static_cast<uint32_t>(node.mesh) < model.meshes_count)
		{
			imported_node.mesh_indices.push_back(static_cast<uint32_t>(node.mesh));
			loaded_model.mesh_instances.push_back({ static_cast<uint32_t>(node.mesh), transform, node_index });
		}
		for (uint32_t child = 0; child < node.children_count; ++child)
		{
			pending.push_back({ node.children[child], transform, node_index });
		}
	}
}


LoadedModelData loadModelFromGltf(const std::string& file_path)
{
	tinygltf3::Model model;
	ASSERT_MSG_RETURN(parseModelFromFile(file_path, model), LoadedModelData{}, "Failed to parse glTF model");

	LoadedModelData loaded_model{};
	fillTexturesAndMaterials(model, loaded_model, file_path);
	collectMeshInstances(*model.get(), loaded_model);
	for (uint32_t mesh_index = 0; mesh_index < model->meshes_count; ++mesh_index)
	{
		const tg3_mesh& mesh = model->meshes[mesh_index];
		for (uint32_t primitive_index = 0; primitive_index < mesh.primitives_count; ++primitive_index)
		{
			LoadedPrimitiveData primitive_data{};
			primitive_data.mesh_index = mesh_index;
			primitive_data.primitive_index = primitive_index;
			primitive_data.material_index = mesh.primitives[primitive_index].material;
			primitive_data.mesh_data = loadPrimitiveFromModel(model, mesh.primitives[primitive_index]);

			if (!primitive_data.mesh_data.vertices.empty() && !primitive_data.mesh_data.indices.empty())
			{
				loaded_model.primitives.push_back(std::move(primitive_data));
			}
		}
	}

	return loaded_model;
}




}  // namespace asset
