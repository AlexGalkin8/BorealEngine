#include "radeonraysscene.hpp"

#include "interface/commandlist.h"
#include "interface/d3d12/d3d12radeonrays.hpp"
#include "interface/gpuresourcemanager.h"
#include "interface/renderdevice.h"
#include "rendermeshcache.hpp"
#include "staticmeshdraw.hpp"

#include <engine/core/utility/log.h>
#include <engine/core/utility/profiler.h>

#include <array>
#include <cmath>
#include <numeric>
#include <unordered_map>


namespace render {

namespace {

using State = EResourceState;

struct SurfaceVertex
{
	math::Vector2 base_uv;
	math::Vector2 metallic_uv;
	math::Vector3 color;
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
};

static_assert(sizeof(SurfaceVertex) == 28);
static_assert(sizeof(SurfaceTriangle) == 16);
static_assert(sizeof(SurfaceMaterial) == 28);

}  // namespace


struct RadeonRaysScene::Buffers
{
	explicit RadeonRaysScene::Buffers(GpuResourceManager& resource_manager)
		: resources(resource_manager)
	{
	}

	Buffers(const Buffers&) = delete;
	Buffers& operator=(const Buffers&) = delete;

	IBuffer* allocate(size_t size, uint32_t stride, EBufferUsage usage, const char* name)
	{
		if (size == 0)
		{
			return nullptr;
		}
		IBuffer* buffer = resources.createBuffer({ size, 0, stride, usage });
		if (buffer)
		{
			SET_RENDER_OBJECT_DEBUG_NAME(*buffer, name);
			buffers.push_back(buffer);
		}
		return buffer;
	}

	~Buffers()
	{
		for (IBuffer* buffer : buffers)
		{
			if (buffer)
			{
				resources.releaseBuffer(*buffer);
			}
		}
	}

	GpuResourceManager& resources;
	std::vector<IBuffer*> buffers;
};

std::unique_ptr<RadeonRaysScene> RadeonRaysScene::create(IRenderDevice& device)
{
	auto tracer = D3D12RadeonRays::create(device);
	if (!tracer)
	{
		LOG_WARNING("Radeon Rays", "Runtime unavailable. Build it with engine/third_party/radeonrays/build.ps1.");
		return nullptr;
	}
	return std::unique_ptr<RadeonRaysScene>(new RadeonRaysScene(device, std::move(tracer)));
}


RadeonRaysScene::RadeonRaysScene(IRenderDevice& device, std::unique_ptr<D3D12RadeonRays> tracer)
	: device_(device)
	, tracer_(std::move(tracer))
{
}


RadeonRaysScene::~RadeonRaysScene()
{
	if (last_fence_)
	{
		device_.waitForDirectQueue(last_fence_);
	}
}


bool RadeonRaysScene::prepare(std::span<const StaticMeshDraw> draws, uint64_t version, const ITexture* white_texture)
{
	const bool build_bvh = !geometry_.bvh || version != geometry_.version;
	if (!build_bvh && (!white_texture || geometry_.vertices))
	{
		return true;
	}
	return build(draws, version, white_texture, build_bvh);
}


void RadeonRaysScene::recordSubmission(FenceValue fence)
{
	tracer_->recordSubmission(fence);
	if (fence != 0)
	{
		last_fence_ = fence;
		for (auto& entry : retired_)
		{
			if (entry.fence == 0)
			{
				entry.fence = fence;
			}
		}
	}
	std::erase_if(retired_, [this](const auto& entry)
	{
		return entry.fence != 0 && device_.isDirectQueueComplete(entry.fence);
	});
}


bool RadeonRaysScene::build(std::span<const StaticMeshDraw> draws, uint64_t version, const ITexture* white_texture, bool build_bvh)
{
	PROFILE_CPU("Prepare Radeon Rays scene");
	size_t triangle_count = 0;
	for (const StaticMeshDraw& draw : draws)
	{
		if (draw.mesh.source_geometry && draw.mesh.alpha_mode == asset::EAlphaMode::kOpaque)
		{
			const size_t mesh_triangle_count = draw.mesh.source_geometry->indices.size() / 3;
			if (mesh_triangle_count > UINT32_MAX / 3 - triangle_count)
			{
				return false;
			}
			triangle_count += mesh_triangle_count;
		}
	}
	std::vector<math::Vector3> vertices;
	std::vector<SurfaceTriangle> triangles;
	std::vector<SurfaceMaterial> materials;
	std::vector<SurfaceVertex> surface_vertices;
	std::vector<DescriptorResource> textures;
	std::unordered_map<const ITexture*, uint32_t> texture_slots;
	if (white_texture)
	{
		textures.push_back(DescriptorResource::textureSRV(white_texture));
		texture_slots.emplace(white_texture, 0u);
	}
	std::unordered_map<const asset::LoadedMeshData*, uint32_t> vertex_offsets;
	vertices.reserve(triangle_count * 3);
	if (white_texture)
	{
		triangles.reserve(triangle_count);
		materials.reserve(draws.size());
	}
	const auto texture_slot = [&](const ITexture* texture) -> uint32_t
	{
		if (!texture)
		{
			return 0;
		}
		const auto [slot, inserted] = texture_slots.try_emplace(texture, static_cast<uint32_t>(textures.size()));
		if (inserted)
		{
			textures.push_back(DescriptorResource::textureSRV(texture));
		}
		return slot->second;
	};
	math::AABB bounds;
	for (const StaticMeshDraw& draw : draws)
	{
		if (!draw.mesh.source_geometry || draw.mesh.alpha_mode != asset::EAlphaMode::kOpaque)
		{
			continue;
		}
		const auto& mesh = *draw.mesh.source_geometry;
		uint32_t surface_offset = 0;
		const uint32_t material_index = static_cast<uint32_t>(materials.size());
		if (white_texture)
		{
			const auto [offset, inserted] = vertex_offsets.try_emplace(&mesh, static_cast<uint32_t>(surface_vertices.size()));
			surface_offset = offset->second;
			if (inserted)
			{
				if (mesh.vertices.size() > UINT32_MAX - surface_vertices.size())
				{
					return false;
				}
				for (const auto& vertex : mesh.vertices)
				{
					surface_vertices.push_back({ { vertex.texcoord[0], vertex.texcoord[1] },
						{ vertex.metallic_roughness_texcoord[0], vertex.metallic_roughness_texcoord[1] },
						{ vertex.color[0], vertex.color[1], vertex.color[2] } });
				}
			}
			const MaterialConstants& material = draw.mesh.material;
			const float* color = material.base_color_factor;
			const bool has_metallic_map = material.material_texture_type == EMaterialTextureType::kMetallicRoughness;
			materials.push_back({ { color[0], color[1], color[2] }, material.metallic_factor,
				texture_slot(draw.mesh.base_color_texture), has_metallic_map ? texture_slot(draw.mesh.material_texture) : 0u,
				material.flags });
		}
		for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3)
		{
			std::array<math::Vector3, 3> world_vertices;
			SurfaceTriangle triangle{ {}, material_index };
			for (uint32_t corner = 0; corner < 3; ++corner)
			{
				const uint32_t order = draw.mirrored && corner != 0 ? 3 - corner : corner;
				const uint32_t index = mesh.indices[i + order];
				if (index >= mesh.vertices.size())
				{
					return false;
				}
				const float* position = mesh.vertices[index].position;
				const math::Vector4 world = draw.world * math::Vector4{ position[0], position[1], position[2], 1.0f };
				const math::Vector3 point{ world.x, world.y, world.z };
				if (!std::isfinite(point.x) || !std::isfinite(point.y) || !std::isfinite(point.z))
				{
					return false;
				}
				world_vertices[corner] = point;
				triangle.vertices[corner] = surface_offset + index;
			}
			const float area_squared = (world_vertices[1] - world_vertices[0]).cross(world_vertices[2] - world_vertices[0]).lengthSq();
			if (!std::isfinite(area_squared) || area_squared <= 1e-20f)
			{
				continue;
			}
			for (const auto& point : world_vertices)
			{
				vertices.push_back(point);
				bounds.expand(point);
			}
			if (white_texture)
			{
				triangles.push_back(triangle);
			}
		}
	}

	if (vertices.empty())
	{
		return false;
	}

	const auto vertex_count = static_cast<uint32_t>(vertices.size());
	// A late material upload must follow the same primitive order as the current hierarchy.
	if (!build_bvh && vertex_count != geometry_.vertex_count)
	{
		return false;
	}

	auto& resources = device_.getResourceManager();
	auto temporary = std::make_unique<Buffers>(resources);
	auto hierarchy = std::make_unique<Buffers>(resources);
	auto surface = std::make_unique<Buffers>(resources);
	constexpr auto structured = EBufferUsage::kStructured;
	constexpr auto uav = EBufferUsage::kUnorderedAccess;
	auto& vertex_owner = white_texture ? *surface : *temporary;
	IBuffer* world_vertices = vertex_owner.allocate(vertices.size() * sizeof(vertices.front()), sizeof(math::Vector3),
		structured | uav, "RadeonSceneVertices");
	if (!world_vertices)
	{
		return false;
	}
	RadeonRaysSceneGeometry next;
	next.version = version;
	next.vertex_count = vertex_count;
	next.bounds = bounds;
	next.trace_distance = std::sqrt(bounds.size().lengthSq());
	next.bvh = geometry_.bvh;
	next.textures = std::move(textures);
	if (white_texture)
	{
		next.vertices = world_vertices;
		next.triangles = surface->allocate(triangles.size() * sizeof(SurfaceTriangle), sizeof(SurfaceTriangle), structured, "RadeonSceneTriangles");
		next.materials = surface->allocate(materials.size() * sizeof(SurfaceMaterial), sizeof(SurfaceMaterial), structured, "RadeonSceneMaterials");
		next.surface_vertices = surface->allocate(surface_vertices.size() * sizeof(SurfaceVertex), sizeof(SurfaceVertex), structured,
			"RadeonSceneSurfaceVertices");
		if (!next.triangles || !next.materials || !next.surface_vertices)
		{
			return false;
		}
	}

	IBuffer* index_buffer = nullptr;
	IBuffer* scratch = nullptr;
	std::vector<uint32_t> indices;
	if (build_bvh)
	{
		indices.resize(vertex_count);
		std::iota(indices.begin(), indices.end(), 0u);
		index_buffer = temporary->allocate(indices.size() * sizeof(uint32_t), sizeof(uint32_t), structured | uav, "RadeonSceneIndices");
		size_t result_size = 0;
		size_t scratch_size = 0;
		if (!index_buffer || !tracer_->getBuildSizes(*world_vertices, *index_buffer, vertex_count, result_size, scratch_size))
		{
			return false;
		}
		next.bvh = hierarchy->allocate(result_size, 4, uav, "RadeonSceneBvh");
		scratch = temporary->allocate(scratch_size, 4, uav, "RadeonSceneBuildScratch");
		if (!next.bvh || !scratch)
		{
			return false;
		}
	}

	const char* label = build_bvh ? "Build Radeon Rays scene BVH" : "Upload Radeon Rays surfaces";
	ICommandList& commands = device_.acquireCommandList(ECommandListType::kDirect, label);
	const auto upload = [&]<typename T>(IBuffer& buffer, const std::vector<T>& data, State state = State::kCommon)
	{
		if (!commands.uploadBuffer(buffer, data.data(), data.size() * sizeof(T)))
		{
			return false;
		}
		commands.transitionBuffer(buffer, State::kShaderResource, state);
		return true;
	};
	bool ready = upload(*world_vertices, vertices, build_bvh ? State::kUnorderedAccess : State::kCommon) &&
		(!white_texture || (upload(*next.triangles, triangles) && upload(*next.materials, materials) &&
			upload(*next.surface_vertices, surface_vertices)));
	if (ready && build_bvh)
	{
		ready = upload(*index_buffer, indices, State::kUnorderedAccess);
		if (ready)
		{
			commands.transitionBuffer(*next.bvh, State::kCommon, State::kUnorderedAccess);
			commands.transitionBuffer(*scratch, State::kCommon, State::kUnorderedAccess);
			ready = tracer_->build(commands, *world_vertices, *index_buffer, vertex_count, *next.bvh, *scratch);
			for (IBuffer* buffer : { world_vertices, index_buffer, next.bvh, scratch })
			{
				commands.transitionBuffer(*buffer, State::kUnorderedAccess, State::kCommon);
			}
		}
	}
	device_.submitCommandList(commands);
	retired_.push_back({ std::move(temporary) });
	if (!ready)
	{
		retired_.push_back({ std::move(hierarchy) });
		retired_.push_back({ std::move(surface) });
		return false;
	}
	if (build_bvh)
	{
		if (bvh_buffers_)
		{
			retired_.push_back({ std::move(bvh_buffers_) });
		}
		bvh_buffers_ = std::move(hierarchy);
		LOG_INFO("Radeon Rays", "Built shared scene BVH for revision {} with {} triangles.", version, vertex_count / 3);
	}
	if (surface_buffers_)
	{
		retired_.push_back({ std::move(surface_buffers_) });
	}
	surface_buffers_ = std::move(surface);
	geometry_ = std::move(next);
	return true;
}

}  // namespace render
