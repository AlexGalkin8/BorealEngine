#pragma once

#include "interface/commandlist.h"

#include <engine/math/vector.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>


namespace asset { struct LoadedMeshData; }

namespace render {

struct StaticMeshDraw;

// CPU data matching the hit shading buffers. Triangles follow the accepted primitive order.
struct RayTracingMaterials
{
	struct SurfaceVertex
	{
		math::Vector2 base_uv;
		math::Vector2 metallic_uv;
		math::Vector3 color;
		math::Vector3 normal;
	};

	struct SurfaceTriangle
	{
		uint32_t vertices[3];
		uint32_t material;
	};

	struct SurfaceMaterial
	{
		math::Vector3 base_color_factor;
		float metallic_factor;
		uint32_t base_color_texture;
		uint32_t metallic_texture;
		uint32_t flags;
		math::Vector3 normal_x;
		math::Vector3 normal_y;
		math::Vector3 normal_z;
	};

	static_assert(sizeof(SurfaceVertex) == 40);
	static_assert(sizeof(SurfaceTriangle) == 16);
	static_assert(sizeof(SurfaceMaterial) == 64);

	// Keep lookup tables only for the duration of geometry preparation.
	class Builder
	{
	public:
		Builder(RayTracingMaterials& output, const ITexture& white_texture, size_t triangle_count, size_t draw_count, bool track_offsets);
		bool beginDraw(const StaticMeshDraw& draw);

		void appendTriangle(const std::array<uint32_t, 3>& indices)
		{
			output_.triangles.push_back({ { vertex_offset_ + indices[0], vertex_offset_ + indices[1], vertex_offset_ + indices[2] },
				static_cast<uint32_t>(output_.materials.size() - 1) });
		}

	private:
		uint32_t textureSlot(const ITexture* texture);

		RayTracingMaterials& output_;
		bool track_offsets_;
		uint32_t vertex_offset_ = 0;
		std::unordered_map<const ITexture*, uint32_t> texture_slots_;
		std::unordered_map<const asset::LoadedMeshData*, uint32_t> vertex_offsets_;
	};

	std::vector<SurfaceTriangle> triangles;
	std::vector<SurfaceMaterial> materials;
	std::vector<SurfaceVertex> surface_vertices;
	std::vector<DescriptorResource> textures;
	std::vector<uint32_t> surface_offsets;
};

}  // namespace render
