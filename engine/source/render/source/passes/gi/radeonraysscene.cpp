#include "radeonraysscene.hpp"

#include "interface/commandlist.h"
#include "interface/d3d12/d3d12radeonrays.hpp"
#include "interface/gpuresourcemanager.h"
#include "interface/renderdevice.h"
#include "rendermeshcache.hpp"
#include "staticmeshdraw.hpp"

#include <engine/core/utility/log.h>
#include <engine/core/utility/profiler.h>
#include <engine/render/renderer.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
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

struct SpatialDraw
{
	uint64_t vertex_id;
	uint64_t index_id;
	math::Matrix4x4 world;
	uint32_t first_triangle;
	uint32_t triangle_count;

	bool operator==(const SpatialDraw&) const = default;
};

struct SpatialTriangle
{
	math::Vector3 center;
	uint32_t index;
};

struct SpatialCluster
{
	uint32_t first_primitive;
	uint32_t primitive_count;
	IBuffer* result = nullptr;
};

void partitionSpatialTriangles(std::span<SpatialTriangle> triangles, std::span<const math::Vector3> vertices,
	uint32_t first, uint32_t max_triangles, std::vector<SpatialCluster>& clusters)
{
	if (triangles.size() <= max_triangles)
	{
		clusters.push_back({ first, static_cast<uint32_t>(triangles.size()) });
		return;
	}
	math::AABB bounds;
	for (const SpatialTriangle& triangle : triangles)
	{
		bounds.expand(triangle.center);
	}
	const math::Vector3 extent = bounds.size();
	constexpr uint32_t kBinCount = 16;
	struct Bin
	{
		math::AABB bounds;
		uint32_t count = 0;
	};
	// Evaluate a binned surface area heuristic over the three centroid axes.
	std::array<std::array<Bin, kBinCount>, 3> bins{};
	const auto bin_index = [&](const SpatialTriangle& triangle, uint32_t axis)
	{
		const float position = (triangle.center[axis] - bounds.min[axis]) / extent[axis];
		return std::min(kBinCount - 1, static_cast<uint32_t>(std::clamp(position, 0.0f, 1.0f) * kBinCount));
	};
	for (const SpatialTriangle& triangle : triangles)
	{
		math::AABB triangle_bounds;
		for (uint32_t corner = 0; corner < 3; ++corner)
		{
			triangle_bounds.expand(vertices[size_t{ triangle.index } * 3 + corner]);
		}
		for (uint32_t axis = 0; axis < 3; ++axis)
		{
			if (extent[axis] > 0.0f && std::isfinite(extent[axis]))
			{
				Bin& bin = bins[axis][bin_index(triangle, axis)];
				++bin.count;
				bin.bounds.expand(triangle_bounds);
			}
		}
	}
	const auto cost = [](const Bin& bin)
	{
		const math::Vector3 size = bin.bounds.size();
		return static_cast<double>(bin.count) * (static_cast<double>(size.x) * size.y +
			static_cast<double>(size.x) * size.z + static_cast<double>(size.y) * size.z);
	};
	double best_cost = std::numeric_limits<double>::max();
	uint32_t best_axis = 0;
	uint32_t best_split = kBinCount;
	// Bound split imbalance to keep the cluster build depth and cluster count practical.
	const size_t min_child = triangles.size() / 8;
	for (uint32_t axis = 0; axis < 3; ++axis)
	{
		std::array<Bin, kBinCount> suffix{};
		for (uint32_t i = kBinCount; i-- > 0;)
		{
			if (i + 1 < kBinCount)
			{
				suffix[i] = suffix[i + 1];
			}
			if (bins[axis][i].count)
			{
				suffix[i].count += bins[axis][i].count;
				suffix[i].bounds.expand(bins[axis][i].bounds);
			}
		}
		Bin prefix;
		for (uint32_t i = 0; i + 1 < kBinCount; ++i)
		{
			if (bins[axis][i].count)
			{
				prefix.count += bins[axis][i].count;
				prefix.bounds.expand(bins[axis][i].bounds);
			}
			const Bin& right = suffix[i + 1];
			if (prefix.count < min_child || right.count < min_child || !prefix.count || !right.count)
			{
				continue;
			}
			const double candidate = cost(prefix) + cost(right);
			if (candidate < best_cost)
			{
				best_cost = candidate;
				best_axis = axis;
				best_split = i;
			}
		}
	}
	size_t middle = triangles.size() / 2;
	if (best_split < kBinCount)
	{
		middle = std::partition(triangles.begin(), triangles.end(), [&](const SpatialTriangle& triangle)
		{
			return bin_index(triangle, best_axis) <= best_split;
		}) - triangles.begin();
	}
	else
	{
		uint32_t axis = extent.y > extent.x ? 1 : 0;
		axis = extent.z > extent[axis] ? 2 : axis;
		std::nth_element(triangles.begin(), triangles.begin() + middle, triangles.end(), [axis](const SpatialTriangle& a, const SpatialTriangle& b)
		{
			return a.center[axis] < b.center[axis] || (a.center[axis] == b.center[axis] && a.index < b.index);
		});
	}
	partitionSpatialTriangles(triangles.first(middle), vertices, first, max_triangles, clusters);
	partitionSpatialTriangles(triangles.subspan(middle), vertices, first + static_cast<uint32_t>(middle), max_triangles, clusters);
}

static_assert(sizeof(SurfaceVertex) == 40);
static_assert(sizeof(SurfaceTriangle) == 16);
static_assert(sizeof(SurfaceMaterial) == 64);

std::span<const uint32_t> getRayTracingIndices(const RenderMesh& mesh, ERayTracingGeometryLod lod)
{
	if (mesh.source_lods)
	{
		// A mesh may lack a simplified level. Use the nearest available finer geometry.
		for (size_t level = std::min(static_cast<size_t>(lod), mesh.source_lods->size()); level > 0; --level)
		{
			const auto& indices = (*mesh.source_lods)[level - 1].indices;
			if (!indices.empty())
			{
				return indices;
			}
		}
	}
	return mesh.source_geometry->indices;
}

}  // namespace


struct RadeonRaysScene::Buffers
{
	struct CachedBlas
	{
		std::shared_ptr<Buffers> storage;
		IBuffer* result = nullptr;
		uint64_t vertex_id = 0;
		uint64_t index_id = 0;
		std::vector<uint32_t> indices;
	};

	struct SpatialData
	{
		std::shared_ptr<Buffers> storage;
		std::vector<SpatialDraw> draws;
		std::vector<SpatialCluster> clusters;
		IBuffer* primitive_remap = nullptr;
		uint32_t max_triangles = 0;
	};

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
		if (registered_bvh)
		{
			tracer->releaseScene(*registered_bvh);
		}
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
	D3D12RadeonRays* tracer = nullptr;
	IBuffer* registered_bvh = nullptr;
	std::unordered_map<const RenderMesh*, CachedBlas> mesh_blas;
	std::shared_ptr<SpatialData> spatial;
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


bool RadeonRaysScene::prepare(std::span<const StaticMeshDraw> draws, uint64_t version, ERayTracingGeometryLod lod,
	const ITexture* white_texture)
{
	const bool build_bvh = !geometry_.bvh || version != source_version_ || lod != geometry_lod_ ||
		requested_mode_ != previous_requested_mode_ ||
		(requested_mode_ == ERayTracingBvhMode::kSpatialClusters && requested_cluster_triangles_ != previous_cluster_triangles_);
	if (!build_bvh && (!white_texture || geometry_.vertices))
	{
		return true;
	}
	const bool instanced = requested_mode_ == ERayTracingBvhMode::kMeshInstances || requested_mode_ == ERayTracingBvhMode::kSpatialClusters;
	if (build_bvh && instanced)
	{
		if (tracer_->supportsInstancing() && build(draws, version, lod, white_texture, true, requested_mode_))
		{
			previous_requested_mode_ = requested_mode_;
			previous_cluster_triangles_ = requested_cluster_triangles_;
			return true;
		}
		LOG_WARNING("Radeon Rays", "Instanced BVH unavailable for this scene, using the flat hierarchy.");
	}
	const bool ready = build(draws, version, lod, white_texture, build_bvh, instanced ? ERayTracingBvhMode::kFlat : requested_mode_);
	if (ready)
	{
		previous_requested_mode_ = requested_mode_;
		previous_cluster_triangles_ = requested_cluster_triangles_;
	}
	return ready;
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

void RadeonRaysScene::setBvhMode(ERayTracingBvhMode mode, uint32_t cluster_triangles)
{
	requested_mode_ = mode;
	requested_cluster_triangles_ = std::clamp(cluster_triangles, kRayTracingClusterTriangleCounts[0],
		kRayTracingClusterTriangleCounts[std::size(kRayTracingClusterTriangleCounts) - 1]);
}


bool RadeonRaysScene::build(std::span<const StaticMeshDraw> draws, uint64_t version, ERayTracingGeometryLod lod,
	const ITexture* white_texture, bool build_bvh, ERayTracingBvhMode mode)
{
	PROFILE_CPU("Prepare Radeon Rays scene");
	const bool instanced = mode == ERayTracingBvhMode::kMeshInstances || mode == ERayTracingBvhMode::kSpatialClusters;
	const bool spatial = mode == ERayTracingBvhMode::kSpatialClusters;
	const bool compressed_wide = mode == ERayTracingBvhMode::kCompressedWide4;
	const uint32_t wide_width = mode == ERayTracingBvhMode::kWide4 || compressed_wide ? 4u : mode == ERayTracingBvhMode::kWide8 ? 8u : 0u;
	std::unordered_map<const RenderMesh*, size_t> instance_counts;
	std::unordered_set<uint64_t> moving_meshes;
	size_t triangle_count = 0;
	for (const StaticMeshDraw& draw : draws)
	{
		if (draw.mesh.source_geometry && draw.mesh.alpha_mode == asset::EAlphaMode::kOpaque)
		{
			if (spatial)
			{
				++instance_counts[&draw.mesh];
			}
			if (build_bvh && draw.mesh.vertex_buffer)
			{
				const uint64_t id = draw.mesh.vertex_buffer->getID();
				if (moving_meshes_.contains(id) || (draw.motion.has_history && draw.previous_world != draw.world))
				{
					moving_meshes.insert(id);
				}
			}
			const size_t mesh_triangle_count = getRayTracingIndices(draw.mesh, lod).size() / 3;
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
	struct BlasBuild
	{
		const RenderMesh* mesh = nullptr;
		size_t spatial_cluster = 0;
		std::vector<math::Vector3> positions;
		std::vector<uint32_t> indices;
		IBuffer* result = nullptr;
		bool cached = false;
	};
	std::vector<BlasBuild> blas_builds;
	std::unordered_map<const RenderMesh*, size_t> mesh_blas;
	std::vector<RadeonRaysInstance> instances;
	std::vector<size_t> instance_blas;
	std::vector<RadeonRaysInstanceHitRemap> hit_remap;
	std::vector<SpatialDraw> spatial_draws;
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
		const auto mesh_indices = getRayTracingIndices(draw.mesh, lod);
		const uint64_t vertex_id = draw.mesh.vertex_buffer ? draw.mesh.vertex_buffer->getID() : 0;
		const uint64_t index_id = draw.mesh.index_buffer ? draw.mesh.index_buffer->getID() : 0;
		// Repeated meshes and meshes observed changing transform retain their local-space BLAS.
		const bool mesh_instance = instanced && (!spatial || instance_counts.at(&draw.mesh) > 1 || moving_meshes.contains(vertex_id));
		const uint32_t first_triangle = static_cast<uint32_t>(vertices.size() / 3);
		std::vector<uint32_t> local_indices;
		if (mesh_instance)
		{
			const math::Vector3 x{ draw.world.m00, draw.world.m10, draw.world.m20 };
			const math::Vector3 y{ draw.world.m01, draw.world.m11, draw.world.m21 };
			const math::Vector3 z{ draw.world.m02, draw.world.m12, draw.world.m22 };
			const float determinant = x.dot(y.cross(z));
			if (!std::isfinite(determinant) || std::abs(determinant) <= 1e-12f)
			{
				return false;
			}
			local_indices.reserve(mesh_indices.size());
		}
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
						{ vertex.color[0], vertex.color[1], vertex.color[2] }, { vertex.normal[0], vertex.normal[1], vertex.normal[2] } });
				}
			}
			const MaterialConstants& material = draw.mesh.material;
			const float* color = material.base_color_factor;
			const bool has_metallic_map = material.material_texture_type == EMaterialTextureType::kMetallicRoughness;
			const math::Vector3 axis_x{ draw.world.m00, draw.world.m10, draw.world.m20 };
			const math::Vector3 axis_y{ draw.world.m01, draw.world.m11, draw.world.m21 };
			const math::Vector3 axis_z{ draw.world.m02, draw.world.m12, draw.world.m22 };
			const math::Vector3 normal_x = axis_y.cross(axis_z);
			const float determinant = axis_x.dot(normal_x);
			const float world_sign = determinant == 0.0f ? 0.0f : (determinant < 0.0f ? -1.0f : 1.0f);
			// Store the signed inverse-transpose cofactors per draw so mesh vertices remain shared between instances.
			materials.push_back({ { color[0], color[1], color[2] }, material.metallic_factor,
				texture_slot(draw.mesh.base_color_texture), has_metallic_map ? texture_slot(draw.mesh.material_texture) : 0u,
				material.flags, normal_x * world_sign, axis_z.cross(axis_x) * world_sign, axis_x.cross(axis_y) * world_sign });
		}
		for (size_t i = 0; i + 2 < mesh_indices.size(); i += 3)
		{
			std::array<math::Vector3, 3> world_vertices;
			SurfaceTriangle triangle{ {}, material_index };
			for (uint32_t corner = 0; corner < 3; ++corner)
			{
				const uint32_t order = draw.mirrored && corner != 0 ? 3 - corner : corner;
				const uint32_t index = mesh_indices[i + order];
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
			if (mesh_instance)
			{
				local_indices.insert(local_indices.end(), mesh_indices.begin() + i, mesh_indices.begin() + i + 3);
			}
		}
		if (mesh_instance && !local_indices.empty())
		{
			const auto [entry, inserted] = mesh_blas.try_emplace(&draw.mesh, blas_builds.size());
			if (inserted)
			{
				auto& blas = blas_builds.emplace_back();
				blas.mesh = &draw.mesh;
				blas.positions.reserve(mesh.vertices.size());
				for (const auto& vertex : mesh.vertices)
				{
					blas.positions.push_back({ vertex.position[0], vertex.position[1], vertex.position[2] });
				}
				blas.indices = std::move(local_indices);
			}
			else if (blas_builds[entry->second].indices != local_indices)
			{
				// Degenerate triangles can depend on the instance transform.
				return false;
			}
			instances.push_back({ nullptr, draw.world });
			instance_blas.push_back(entry->second);
			hit_remap.push_back({ first_triangle, static_cast<uint32_t>(vertices.size() / 3) - first_triangle, draw.mirrored ? 1u : 0u });
		}
		else if (spatial && !mesh_instance && vertices.size() / 3 > first_triangle)
		{
			spatial_draws.push_back({ vertex_id, index_id, draw.world, first_triangle,
				static_cast<uint32_t>(vertices.size() / 3) - first_triangle });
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
	bool reuse_spatial = false;
	std::vector<uint32_t> spatial_primitive_ids;
	if (!spatial_draws.empty())
	{
		PROFILE_CPU("Partition static ray tracing geometry");
		const auto previous = bvh_buffers_ ? bvh_buffers_->spatial : nullptr;
		const bool valid_ids = std::ranges::all_of(spatial_draws, [](const SpatialDraw& draw) { return draw.vertex_id && draw.index_id; });
		reuse_spatial = previous && valid_ids && lod == geometry_lod_ &&
			previous->max_triangles == requested_cluster_triangles_ && previous->draws == spatial_draws;
		if (reuse_spatial)
		{
			hierarchy->spatial = previous;
		}
		else
		{
			hierarchy->spatial = std::make_shared<Buffers::SpatialData>();
			auto& data = *hierarchy->spatial;
			data.storage = std::make_shared<Buffers>(resources);
			data.draws = std::move(spatial_draws);
			data.max_triangles = requested_cluster_triangles_;
			std::vector<SpatialTriangle> spatial_triangles;
			const size_t static_triangle_count = std::accumulate(data.draws.begin(), data.draws.end(), size_t{ 0 },
				[](size_t sum, const SpatialDraw& draw) { return sum + draw.triangle_count; });
			spatial_triangles.reserve(static_triangle_count);
			for (const SpatialDraw& draw : data.draws)
			{
				for (uint32_t index = draw.first_triangle; index < draw.first_triangle + draw.triangle_count; ++index)
				{
					const size_t vertex = size_t{ index } * 3;
					const math::Vector3 center = vertices[vertex] / 3.0f + vertices[vertex + 1] / 3.0f + vertices[vertex + 2] / 3.0f;
					spatial_triangles.push_back({ center, index });
				}
			}
			partitionSpatialTriangles(spatial_triangles, vertices, 0, data.max_triangles, data.clusters);
			spatial_primitive_ids.reserve(spatial_triangles.size());
			for (const SpatialTriangle& triangle : spatial_triangles)
			{
				spatial_primitive_ids.push_back(triangle.index);
			}
			data.primitive_remap = data.storage->allocate(spatial_primitive_ids.size() * sizeof(uint32_t), sizeof(uint32_t),
				structured, "RadeonSpatialPrimitiveRemap");
			if (!data.primitive_remap)
			{
				return false;
			}
		}
		const auto& data = *hierarchy->spatial;
		for (size_t i = 0; i < data.clusters.size(); ++i)
		{
			const SpatialCluster& cluster = data.clusters[i];
			auto& blas = blas_builds.emplace_back();
			blas.spatial_cluster = i;
			blas.result = cluster.result;
			blas.cached = reuse_spatial;
			if (!reuse_spatial)
			{
				blas.positions.reserve(size_t{ cluster.primitive_count } * 3);
				for (uint32_t j = 0; j < cluster.primitive_count; ++j)
				{
					const size_t vertex = size_t{ spatial_primitive_ids[cluster.first_primitive + j] } * 3;
					blas.positions.insert(blas.positions.end(), vertices.begin() + vertex, vertices.begin() + vertex + 3);
				}
				blas.indices.resize(blas.positions.size());
				std::iota(blas.indices.begin(), blas.indices.end(), 0u);
			}
			instances.push_back({ nullptr, math::Matrix4x4::identity() });
			instance_blas.push_back(blas_builds.size() - 1);
			hit_remap.push_back({ cluster.first_primitive, cluster.primitive_count, 0, 1 });
		}
	}
	auto& vertex_owner = white_texture ? *surface : *temporary;
	IBuffer* world_vertices = vertex_owner.allocate(vertices.size() * sizeof(vertices.front()), sizeof(math::Vector3),
		structured | uav, "RadeonSceneVertices");
	if (!world_vertices)
	{
		return false;
	}
	RadeonRaysSceneGeometry next;
	// The history revision also changes when the hierarchy uses a different LOD.
	next.version = geometry_.version + (build_bvh ? 1 : 0);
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
	IBuffer* remap_buffer = nullptr;
	IBuffer* blas_vertices = nullptr;
	IBuffer* blas_indices = nullptr;
	size_t reused_blas = 0;
	std::vector<uint32_t> indices;
	if (instanced)
	{
		size_t result_size = 0;
		size_t scratch_size = 0;
		if (instances.size() > UINT32_MAX || !tracer_->getSceneBuildSizes(static_cast<uint32_t>(instances.size()), result_size, scratch_size))
		{
			return false;
		}
		next.bvh = hierarchy->allocate(result_size, 4, uav, "RadeonSceneTLAS");
		remap_buffer = hierarchy->allocate(hit_remap.size() * sizeof(hit_remap.front()), sizeof(hit_remap.front()), structured,
			"RadeonSceneInstanceRemap");
		size_t max_vertices = 0;
		size_t max_indices = 0;
		for (auto& blas : blas_builds)
		{
			if (blas.cached)
			{
				++reused_blas;
				continue;
			}
			if (blas.mesh)
			{
				const uint64_t vertex_id = blas.mesh->vertex_buffer ? blas.mesh->vertex_buffer->getID() : 0;
				const uint64_t index_id = blas.mesh->index_buffer ? blas.mesh->index_buffer->getID() : 0;
				if (bvh_buffers_ && lod == geometry_lod_ && vertex_id != 0 && index_id != 0)
				{
					const auto cached = bvh_buffers_->mesh_blas.find(blas.mesh);
					if (cached != bvh_buffers_->mesh_blas.end() && cached->second.vertex_id == vertex_id &&
						cached->second.index_id == index_id && cached->second.indices == blas.indices)
					{
						blas.result = cached->second.result;
						blas.cached = true;
						hierarchy->mesh_blas.emplace(blas.mesh, cached->second);
						++reused_blas;
						continue;
					}
				}
			}
			max_vertices = std::max(max_vertices, blas.positions.size());
			max_indices = std::max(max_indices, blas.indices.size());
		}
		if (max_vertices != 0)
		{
			// Reuse the same GPU build inputs for all mesh BLAS builds on this command list.
			blas_vertices = temporary->allocate(max_vertices * sizeof(math::Vector3), sizeof(math::Vector3), uav, "RadeonBLASVertices");
			blas_indices = temporary->allocate(max_indices * sizeof(uint32_t), sizeof(uint32_t), uav, "RadeonBLASIndices");
			if (!blas_vertices || !blas_indices)
			{
				LOG_WARNING("Radeon Rays", "Unable to allocate shared BLAS build inputs.");
				return false;
			}
		}
		for (auto& blas : blas_builds)
		{
			if (blas.cached)
			{
				continue;
			}
			size_t blas_result_size = 0;
			size_t blas_scratch_size = 0;
			if (!tracer_->getBuildSizes(*blas_vertices, *blas_indices,
				static_cast<uint32_t>(blas.positions.size()), static_cast<uint32_t>(blas.indices.size() / 3), blas_result_size, blas_scratch_size))
			{
				LOG_WARNING("Radeon Rays", "Unable to query BLAS size for {} triangles.", blas.indices.size() / 3);
				return false;
			}
			auto storage = blas.mesh ? std::make_shared<Buffers>(resources) : hierarchy->spatial->storage;
			blas.result = storage->allocate(blas_result_size, 4, uav, blas.mesh ? "RadeonMeshBLAS" : "RadeonSpatialBLAS");
			if (!blas.result)
			{
				LOG_WARNING("Radeon Rays", "Unable to allocate BLAS ({} bytes).", blas_result_size);
				return false;
			}
			if (blas.mesh)
			{
				const uint64_t vertex_id = blas.mesh->vertex_buffer ? blas.mesh->vertex_buffer->getID() : 0;
				const uint64_t index_id = blas.mesh->index_buffer ? blas.mesh->index_buffer->getID() : 0;
				hierarchy->mesh_blas.emplace(blas.mesh, Buffers::CachedBlas{ std::move(storage), blas.result, vertex_id, index_id, blas.indices });
			}
			else
			{
				hierarchy->spatial->clusters[blas.spatial_cluster].result = blas.result;
			}
			scratch_size = std::max(scratch_size, blas_scratch_size);
		}
		for (size_t i = 0; i < instances.size(); ++i)
		{
			instances[i].geometry = blas_builds[instance_blas[i]].result;
			instances[i].triangle_count = hit_remap[i].triangle_count;
		}
		scratch = temporary->allocate(scratch_size, 4, uav, "RadeonSceneBuildScratch");
		if (!next.bvh || !scratch || !remap_buffer)
		{
			return false;
		}
	}
	else if (build_bvh)
	{
		indices.resize(vertex_count);
		std::iota(indices.begin(), indices.end(), 0u);
		index_buffer = temporary->allocate(indices.size() * sizeof(uint32_t), sizeof(uint32_t), structured | uav, "RadeonSceneIndices");
		size_t result_size = 0;
		size_t scratch_size = 0;
		if (!index_buffer || !tracer_->getBuildSizes(*world_vertices, *index_buffer, vertex_count, vertex_count / 3, result_size, scratch_size))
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
	bool ready = upload(*world_vertices, vertices, build_bvh && !instanced ? State::kUnorderedAccess : State::kCommon) &&
		(!white_texture || (upload(*next.triangles, triangles) && upload(*next.materials, materials) &&
			upload(*next.surface_vertices, surface_vertices)));
	if (ready && instanced)
	{
		if (hierarchy->spatial && !reuse_spatial)
		{
			ready = upload(*hierarchy->spatial->primitive_remap, spatial_primitive_ids);
		}
		commands.transitionBuffer(*scratch, State::kCommon, State::kUnorderedAccess);
		for (auto& blas : blas_builds)
		{
			if (!ready)
			{
				break;
			}
			if (blas.cached)
			{
				continue;
			}
			ready = upload(*blas_vertices, blas.positions, State::kUnorderedAccess) && upload(*blas_indices, blas.indices, State::kUnorderedAccess);
			if (!ready)
			{
				break;
			}
			commands.transitionBuffer(*blas.result, State::kCommon, State::kUnorderedAccess);
			ready = tracer_->build(commands, *blas_vertices, *blas_indices, static_cast<uint32_t>(blas.positions.size()),
				static_cast<uint32_t>(blas.indices.size() / 3), *blas.result, *scratch);
			commands.transitionBuffer(*blas.result, State::kUnorderedAccess, State::kShaderResource);
			commands.transitionBuffer(*blas_vertices, State::kUnorderedAccess, State::kCommon);
			commands.transitionBuffer(*blas_indices, State::kUnorderedAccess, State::kCommon);
			if (!ready)
			{
				break;
			}
		}
		if (ready && upload(*remap_buffer, hit_remap))
		{
			commands.transitionBuffer(*next.bvh, State::kCommon, State::kUnorderedAccess);
			hierarchy->tracer = tracer_.get();
			hierarchy->registered_bvh = next.bvh;
			IBuffer* primitive_remap = hierarchy->spatial ? hierarchy->spatial->primitive_remap : nullptr;
			const uint32_t first_world_instance = hierarchy->spatial
				? static_cast<uint32_t>(instances.size() - hierarchy->spatial->clusters.size()) : UINT32_MAX;
			ready = tracer_->buildScene(commands, instances, *next.bvh, *scratch, *remap_buffer, primitive_remap, first_world_instance);
			commands.transitionBuffer(*next.bvh, State::kUnorderedAccess, State::kCommon);
		}
		else
		{
			ready = false;
		}
		commands.transitionBuffer(*scratch, State::kUnorderedAccess, State::kCommon);
	}
	else if (ready && build_bvh)
	{
		ready = upload(*index_buffer, indices, State::kUnorderedAccess);
		if (ready)
		{
			commands.transitionBuffer(*next.bvh, State::kCommon, State::kUnorderedAccess);
			commands.transitionBuffer(*scratch, State::kCommon, State::kUnorderedAccess);
			ready = tracer_->build(commands, *world_vertices, *index_buffer, vertex_count, vertex_count / 3, *next.bvh, *scratch);
			if (ready && wide_width != 0)
			{
				if (tracer_->buildWideBvh(commands, *next.bvh, vertex_count / 3, wide_width, compressed_wide))
				{
					hierarchy->tracer = tracer_.get();
					hierarchy->registered_bvh = next.bvh;
				}
				else
				{
					LOG_WARNING("Radeon Rays", "BVH{} conversion unavailable. Using flat BVH.", wide_width);
				}
			}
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
		moving_meshes_ = std::move(moving_meshes);
		const size_t cluster_count = bvh_buffers_->spatial ? bvh_buffers_->spatial->clusters.size() : 0;
		const char* hierarchy_name = spatial ? "spatial BLAS/TLAS" : instanced ? "mesh BLAS/TLAS" : "flat BVH";
		if (!instanced && bvh_buffers_->registered_bvh)
		{
			hierarchy_name = compressed_wide ? "Compressed BVH4" : wide_width == 4 ? "BVH4" : "BVH8";
		}
		LOG_INFO("Radeon Rays", "Built shared {} for revision {} at LOD{} with {} triangles ({} BLAS, {} clusters, {} reused, {} instances).",
			hierarchy_name, version, static_cast<uint32_t>(lod), vertex_count / 3, blas_builds.size(), cluster_count, reused_blas, instances.size());
	}
	if (surface_buffers_)
	{
		retired_.push_back({ std::move(surface_buffers_) });
	}
	surface_buffers_ = std::move(surface);
	geometry_ = std::move(next);
	tracer_->setSortingBounds(geometry_.bounds);
	source_version_ = version;
	geometry_lod_ = lod;
	return true;
}

}  // namespace render
