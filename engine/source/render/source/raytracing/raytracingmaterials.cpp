#include "raytracingmaterials.hpp"

#include "rendermeshcache.hpp"
#include "staticmeshdraw.hpp"

#include <algorithm>
#include <cmath>


namespace render {

namespace {

// SNORM10 XYZ and a signed two-bit handedness. Zero requests the UV-derived frame in the shader.
uint32_t packSurfaceTangent(const float (&tangent)[4])
{
	if (tangent[3] == 0.0f)
	{
		return 0;
	}
	const auto component = [](float value) {
		return static_cast<uint32_t>(std::lround(std::clamp(value, -1.0f, 1.0f) * 511.0f)) & 1023u;
	};
	const uint32_t sign = tangent[3] < 0.0f ? 3u : 1u;
	return component(tangent[0]) | (component(tangent[1]) << 10) | (component(tangent[2]) << 20) | (sign << 30);
}

}  // namespace


RayTracingMaterials::Builder::Builder(RayTracingMaterials& output, const ITexture& white_texture, size_t triangle_count,
	size_t draw_count, bool track_offsets)
	: output_(output)
	, track_offsets_(track_offsets)
{
	output_.triangles.reserve(triangle_count);
	output_.materials.reserve(draw_count);
	output_.textures.push_back(DescriptorResource::textureSRV(&white_texture));
	texture_slots_.emplace(&white_texture, 0u);
}


uint32_t RayTracingMaterials::Builder::textureSlot(const ITexture* texture)
{
	if (!texture)
	{
		return 0;
	}
	const auto [slot, inserted] = texture_slots_.try_emplace(texture, static_cast<uint32_t>(output_.textures.size()));
	if (inserted)
	{
		output_.textures.push_back(DescriptorResource::textureSRV(texture));
	}
	return slot->second;
}


bool RayTracingMaterials::Builder::beginDraw(const StaticMeshDraw& draw)
{
	const auto& mesh = *draw.mesh.source_geometry;
	const auto [offset, inserted] = vertex_offsets_.try_emplace(&mesh, static_cast<uint32_t>(output_.surface_vertices.size()));
	vertex_offset_ = offset->second;
	if (inserted)
	{
		if (mesh.vertices.size() > UINT32_MAX - output_.surface_vertices.size())
		{
			return false;
		}
		for (const auto& vertex : mesh.vertices)
		{
			output_.surface_vertices.push_back({ { vertex.texcoord[0], vertex.texcoord[1] },
				{ vertex.metallic_roughness_texcoord[0], vertex.metallic_roughness_texcoord[1] },
				{ vertex.color[0], vertex.color[1], vertex.color[2] }, { vertex.normal[0], vertex.normal[1], vertex.normal[2] },
				{ vertex.normal_texcoord[0], vertex.normal_texcoord[1] }, packSurfaceTangent(vertex.tangent) });
		}
	}
	if (track_offsets_)
	{
		output_.surface_offsets.push_back(vertex_offset_);
	}
	const MaterialConstants& material = draw.mesh.material;
	const float* color = material.base_color_factor;
	const bool has_material_map = material.material_texture_type != EMaterialTextureType::kNone;
	const math::Vector3 axis_x{ draw.world.m00, draw.world.m10, draw.world.m20 };
	const math::Vector3 axis_y{ draw.world.m01, draw.world.m11, draw.world.m21 };
	const math::Vector3 axis_z{ draw.world.m02, draw.world.m12, draw.world.m22 };
	const math::Vector3 normal_x = axis_y.cross(axis_z);
	const float determinant = axis_x.dot(normal_x);
	const float world_sign = determinant == 0.0f ? 0.0f : (determinant < 0.0f ? -1.0f : 1.0f);
	// Store the signed inverse-transpose cofactors per draw so mesh vertices remain shared between instances.
	output_.materials.push_back({ { color[0], color[1], color[2] }, material.metallic_factor,
		textureSlot(draw.mesh.base_color_texture), has_material_map ? textureSlot(draw.mesh.material_texture) : 0u,
		material.flags, material.roughness_factor,
		normal_x * world_sign, axis_z.cross(axis_x) * world_sign, axis_x.cross(axis_y) * world_sign,
		material.normal_scale != 0.0f ? textureSlot(draw.mesh.normal_texture) : 0u, material.normal_scale,
		axis_x, axis_y, axis_z, world_sign });
	return true;
}

}  // namespace render
