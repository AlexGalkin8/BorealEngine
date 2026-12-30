#include "raytracingbuilder.hpp"
#include "raytracingscene.hpp"

#include "interface/renderdevice.h"
#include "rendermeshcache.hpp"

#include <engine/core/utility/log.h>
#include <engine/core/utility/profiler.h>

#include <algorithm>
#include <numeric>


namespace render {

namespace {

using State = EResourceState;
constexpr auto kStructured = EBufferUsage::kStructured;
constexpr auto kUav = EBufferUsage::kUnorderedAccess;

}  // namespace


RayTracingBuilder::RayTracingBuilder(IRenderDevice& device, IRayTracing& tracer, RayTracingResources& resources,
	RayTracingGeometry& geometry, RayTracingSceneGeometry& next)
	: device_(device)
	, tracer_(tracer)
	, optimization_(tracer.getBvhOptimization())
	, resources_(resources)
	, geometry_(geometry)
	, next_(next)
	, build_(resources.beginBuild())
{
}


bool RayTracingBuilder::canReuseHierarchy() const
{
	const auto* previous = resources_.hierarchy();
	const bool same_partition = previous && previous->spatial_draws == geometry_.spatial_draws &&
		std::ranges::all_of(geometry_.spatial_draws, [](const RayTracingStaticDraw& draw) { return draw.vertex_id && draw.index_id; });
	// Compacted node offsets belong to the original BLAS order. Only replace the local transforms and their primitive mapping.
	return same_partition && !geometry_.instances.empty() && previous->registered_bvh &&
		previous->wide_instances == geometry_.wide_instances && std::ranges::all_of(geometry_.blas_builds, [previous](const auto& blas)
		{
			const auto cached = previous->mesh_blas.find(blas.mesh);
			return cached != previous->mesh_blas.end() && cached->second.matches(*blas.mesh, blas.indices);
		});
}


std::optional<SharedBLASLayout> RayTracingBuilder::preparePartition(uint32_t cluster_triangles)
{
	auto& hierarchy = build_.hierarchy;
	if (!geometry_.spatial_draws.empty())
	{
		PROFILE_CPU("Partition static ray tracing geometry");
		partition_ = RayTracingPartition::build(geometry_.spatial_draws, geometry_.vertices, cluster_triangles);
		if (partition_.clusters.empty())
		{
			return std::nullopt;
		}
		hierarchy->spatial_draws = std::move(geometry_.spatial_draws);
		hierarchy->cluster_count = partition_.clusters.size();
	}
	// Check the traversal encoding before allocating GPU buffers or recording any BLAS work.
	const size_t instance_count = geometry_.instances.size() + partition_.clusters.size();
	uint32_t max_triangles = 0;
	for (const RayTracingInstanceHitRemap& remap : geometry_.hit_remap)
	{
		max_triangles = std::max(max_triangles, remap.triangle_count);
	}
	for (const auto& cluster : partition_.clusters)
	{
		max_triangles = std::max(max_triangles, cluster.primitive_count);
	}
	const auto layout = optimization_->getSharedBLASLayout(instance_count, max_triangles);
	if (!layout)
	{
		LOG_WARNING("Ray Tracing", "Shared BVH layout cannot represent {} instances with up to {} triangles per BLAS.",
			instance_count, max_triangles);
		return std::nullopt;
	}
	if (!partition_.clusters.empty())
	{
		hierarchy->primitive_remap = hierarchy->allocate(partition_.primitive_ids.size() * sizeof(uint32_t), sizeof(uint32_t),
			kStructured, "RaySpatialPrimitiveRemap");
		if (!hierarchy->primitive_remap)
		{
			return std::nullopt;
		}
		geometry_.appendClusters(partition_);
	}
	return layout;
}


bool RayTracingBuilder::prepareInstances(const SharedBLASLayout& layout)
{
	auto& hierarchy = build_.hierarchy;
	auto& temporary = build_.temporary;
	hierarchy->wide_instances = std::move(geometry_.wide_instances);
	size_t result_size = 0;
	size_t scratch_size = 0;
	if (!tracer_.getTLASBuildSizes(static_cast<uint32_t>(geometry_.instances.size()), result_size, scratch_size))
	{
		return false;
	}
	next_.bvh = hierarchy->allocate(result_size, 4, kUav, "RaySceneTLAS");
	remap_buffer_ = hierarchy->allocate(geometry_.hit_remap.size() * sizeof(geometry_.hit_remap.front()),
		sizeof(geometry_.hit_remap.front()), kStructured,
		"RaySceneInstanceRemap");
	size_t max_vertices = 0;
	size_t max_indices = 0;
	geometry_.prepareLocalPositions();
	for (const auto& blas : geometry_.blas_builds)
	{
		max_vertices = std::max(max_vertices, blas.positions.size());
		max_indices = std::max(max_indices, blas.indices.size());
	}
	if (max_vertices != 0)
	{
		// Reuse the same GPU build inputs for all mesh BLAS builds on this command list.
		blas_vertices_ = temporary->allocate(max_vertices * sizeof(math::Vector3), sizeof(math::Vector3), kUav, "RayBLASVertices");
		blas_indices_ = temporary->allocate(max_indices * sizeof(uint32_t), sizeof(uint32_t), kUav, "RayBLASIndices");
		if (!blas_vertices_ || !blas_indices_)
		{
			LOG_WARNING("Ray Tracing", "Unable to allocate shared BLAS build inputs.");
			return false;
		}
	}
	for (auto& blas : geometry_.blas_builds)
	{
		size_t blas_result_size = 0;
		size_t blas_scratch_size = 0;
		if (!tracer_.getBLASBuildSizes(*blas_vertices_, *blas_indices_,
			static_cast<uint32_t>(blas.positions.size()), static_cast<uint32_t>(blas.indices.size() / 3), blas_result_size, blas_scratch_size))
		{
			LOG_WARNING("Ray Tracing", "Unable to query BLAS size for {} triangles.", blas.indices.size() / 3);
			return false;
		}
		blas.result_size = blas_result_size;
		scratch_size = std::max(scratch_size, blas_scratch_size);
	}
	size_t total_bytes = 0;
	for (auto& blas : geometry_.blas_builds)
	{
		total_bytes = (total_bytes + layout.alignment - 1) & ~(layout.alignment - 1);
		blas.result_offset = total_bytes;
		total_bytes += blas.result_size;
	}
	// The compressed build consumes this arena once; fence-retire it with the build inputs.
	binary_arena_ = temporary->allocate(total_bytes, layout.stride, kStructured | kUav, "RayTemporaryBinaryBLAS");
	if (!binary_arena_)
	{
		return false;
	}
	for (auto& blas : geometry_.blas_builds)
	{
		if (blas.mesh)
		{
			const uint64_t vertex_id = blas.mesh->vertex_buffer ? blas.mesh->vertex_buffer->getID() : 0;
			const uint64_t index_id = blas.mesh->index_buffer ? blas.mesh->index_buffer->getID() : 0;
			hierarchy->mesh_blas.emplace(blas.mesh, RayTracingResources::Buffers::CachedBlas{ vertex_id, index_id, blas.indices });
		}
	}
	for (size_t i = 0; i < geometry_.instances.size(); ++i)
	{
		geometry_.instances[i].geometry = binary_arena_;
		geometry_.instances[i].geometry_offset = geometry_.blas_builds[geometry_.instance_blas[i]].result_offset;
		geometry_.instances[i].triangle_count = geometry_.hit_remap[i].triangle_count;
	}
	scratch_ = temporary->allocate(scratch_size, 4, kUav, "RaySceneBuildScratch");
	if (!next_.bvh || !scratch_ || !remap_buffer_)
	{
		return false;
	}
	return true;
}


bool RayTracingBuilder::prepareFlat()
{
	auto& hierarchy = build_.hierarchy;
	auto& temporary = build_.temporary;
	const uint32_t vertex_count = next_.vertex_count;
	indices_.resize(vertex_count);
	std::iota(indices_.begin(), indices_.end(), 0u);
	index_buffer_ = temporary->allocate(indices_.size() * sizeof(uint32_t), sizeof(uint32_t), kStructured | kUav, "RaySceneIndices");
	size_t result_size = 0;
	size_t scratch_size = 0;
	if (!index_buffer_ || !tracer_.getBLASBuildSizes(*build_.world_vertices, *index_buffer_, vertex_count, vertex_count / 3, result_size, scratch_size))
	{
		return false;
	}
	next_.bvh = hierarchy->allocate(result_size, 4, kUav, "RaySceneBvh");
	scratch_ = temporary->allocate(scratch_size, 4, kUav, "RaySceneBuildScratch");
	if (!next_.bvh || !scratch_)
	{
		return false;
	}
	return true;
}


bool RayTracingBuilder::recordInstances(ICommandList& commands)
{
	auto& hierarchy = build_.hierarchy;
	bool ready = true;
	if (hierarchy->primitive_remap)
	{
		ready = RayTracingResources::upload(commands, *hierarchy->primitive_remap, partition_.primitive_ids);
	}
	commands.transitionBuffer(*scratch_, State::kCommon, State::kUnorderedAccess);
	commands.transitionBuffer(*binary_arena_, State::kCommon, State::kUnorderedAccess);
	for (auto& blas : geometry_.blas_builds)
	{
		if (!ready)
		{
			break;
		}
		ready = RayTracingResources::upload(commands, *blas_vertices_, blas.positions, State::kUnorderedAccess) &&
			RayTracingResources::upload(commands, *blas_indices_, blas.indices, State::kUnorderedAccess);
		if (!ready)
		{
			break;
		}
		ready = tracer_.buildBLAS(commands, *blas_vertices_, *blas_indices_, static_cast<uint32_t>(blas.positions.size()),
			static_cast<uint32_t>(blas.indices.size() / 3), *binary_arena_, *scratch_, blas.result_offset);
		commands.bufferUavBarrier(*binary_arena_);
		commands.transitionBuffer(*blas_vertices_, State::kUnorderedAccess, State::kCommon);
		commands.transitionBuffer(*blas_indices_, State::kUnorderedAccess, State::kCommon);
		if (!ready)
		{
			break;
		}
	}
	commands.transitionBuffer(*binary_arena_, State::kUnorderedAccess, State::kShaderResource);
	if (ready && RayTracingResources::upload(commands, *remap_buffer_, geometry_.hit_remap))
	{
		commands.transitionBuffer(*next_.bvh, State::kCommon, State::kUnorderedAccess);
		hierarchy->registered_bvh = next_.bvh;
		const uint32_t first_world_instance = static_cast<uint32_t>(geometry_.instances.size() - hierarchy->cluster_count);
		ready = tracer_.buildTLAS(commands, geometry_.instances, *next_.bvh, *scratch_, *remap_buffer_, hierarchy->primitive_remap,
			first_world_instance);
		commands.transitionBuffer(*next_.bvh, State::kUnorderedAccess, State::kCommon);
	}
	else
	{
		ready = false;
	}
	commands.transitionBuffer(*binary_arena_, State::kShaderResource, State::kCommon);
	commands.transitionBuffer(*scratch_, State::kUnorderedAccess, State::kCommon);
	return ready;
}


bool RayTracingBuilder::recordFlat(ICommandList& commands, const Settings& settings)
{
	auto& hierarchy = build_.hierarchy;
	auto& temporary = build_.temporary;
	const uint32_t vertex_count = next_.vertex_count;
	bool ready = RayTracingResources::upload(commands, *index_buffer_, indices_, State::kUnorderedAccess);
	if (ready)
	{
		IBuffer* binary = next_.bvh;
		commands.transitionBuffer(*binary, State::kCommon, State::kUnorderedAccess);
		commands.transitionBuffer(*scratch_, State::kCommon, State::kUnorderedAccess);
		ready = tracer_.buildBLAS(commands, *build_.world_vertices, *index_buffer_, vertex_count, vertex_count / 3, *binary, *scratch_);
		if (ready && settings.mode == ERayTracingBvhMode::kCompressedWide4 && optimization_)
		{
			if (auto* nodes = optimization_->optimizeBLAS(commands, *binary, vertex_count / 3, settings.leaf_triangles))
			{
				// Retire the conversion input with the build fence. The tracer owns the packed nodes and triangles.
				hierarchy->transferTo(*temporary, *binary);
				next_.bvh = nodes;
				hierarchy->registered_bvh = next_.bvh;
			}
			else
			{
				LOG_WARNING("Ray Tracing", "Compressed BVH4 conversion unavailable. Using flat BVH.");
			}
		}
		for (IBuffer* buffer : { build_.world_vertices, index_buffer_, binary, scratch_ })
		{
			commands.transitionBuffer(*buffer, State::kUnorderedAccess, State::kCommon);
		}
	}
	return ready;
}


#ifndef BOREAL_DEPLOY
void RayTracingBuilder::collectStats(ERayTracingBvhMode mode, ERayTracingGeometryLod lod)
{
	const auto& active = *resources_.hierarchy();
	const bool instanced = mode == ERayTracingBvhMode::kSpatialSharedWide;
	const uint32_t vertex_count = next_.vertex_count;
	BvhStats stats{};
	stats.revision = next_.version;
	stats.mode = !instanced && !active.registered_bvh ? ERayTracingBvhMode::kFlat : mode;
	stats.geometry_lod = static_cast<uint32_t>(lod);
	stats.triangles = vertex_count / 3;
	if (stats.mode != ERayTracingBvhMode::kCompressedWide4)
	{
		stats.binary_memory = tracer_.getBufferMemory(*next_.bvh);
	}
	stats.build_scratch = tracer_.getBufferMemory(*scratch_);
	if (instanced)
	{
		stats.blas_count = static_cast<uint32_t>(geometry_.blas_builds.size());
		stats.instance_count = static_cast<uint32_t>(geometry_.instances.size());
		stats.tlas_nodes = uint64_t{ stats.instance_count } * 2 - 1;
		stats.binary_nodes = stats.tlas_nodes;
		stats.binary_leaves = stats.instance_count;
		stats.remap_memory = tracer_.getBufferMemory(*remap_buffer_);
		if (active.primitive_remap)
		{
			stats.remap_memory += tracer_.getBufferMemory(*active.primitive_remap);
		}
	}
	else if (stats.mode == ERayTracingBvhMode::kFlat)
	{
		stats.binary_nodes = uint64_t{ stats.triangles } * 2 - 1;
		stats.binary_leaves = stats.triangles;
	}
	stats_ = stats;
}
#endif


bool RayTracingBuilder::build(const RayTracingGeometry::Options& options, const Settings& settings, uint64_t version)
{
	const bool reuse_wide = options.instanced && settings.allow_reuse && canReuseHierarchy();
	std::optional<SharedBLASLayout> layout;
	if (options.instanced && !reuse_wide)
	{
		if (!optimization_)
		{
			return false;
		}
		layout = preparePartition(settings.cluster_triangles);
		if (!layout)
		{
			return false;
		}
	}
	if (!build_.prepareSurfaces(geometry_, options, next_))
	{
		return false;
	}
	if (options.build_bvh && !reuse_wide)
	{
		const bool prepared = layout ? prepareInstances(*layout) : prepareFlat();
		if (!prepared)
		{
			return false;
		}
	}

	const char* label = reuse_wide ? "Update compressed wide TLAS" :
		options.build_bvh ? "Build ray tracing scene BVH" : "Upload ray tracing surfaces";
	ICommandList* commands = device_.acquireCommandList(ECommandListType::kDirect, label);
	if (!commands) return false;
	const auto vertex_state = options.build_bvh && !options.instanced ? State::kUnorderedAccess : State::kCommon;
	bool ready = build_.uploadSurfaces(*commands, geometry_, next_, vertex_state);
	if (ready && reuse_wide)
	{
		ready = tracer_.updateTLAS(*commands, *next_.bvh, geometry_.instances, geometry_.hit_remap);
	}
	else if (ready && options.build_bvh)
	{
		ready = options.instanced ? recordInstances(*commands) : recordFlat(*commands, settings);
	}

	using Result = RayTracingResources::Result;
	const auto result = options.build_bvh && !reuse_wide ? Result::kReplaceHierarchy : Result::kKeepHierarchy;
	if (!resources_.submit(*commands, std::move(build_), ready ? result : Result::kFailed)) return false;
	if (!options.build_bvh) return true;

	auto& active = *resources_.hierarchy();
	if (reuse_wide)
	{
		LOG_INFO("Ray Tracing", "Updated compressed wide TLAS for revision {} ({} BLAS reused, {} local instances).",
			version, active.mesh_blas.size() + active.cluster_count, geometry_.instances.size());
	}
	else
	{
		const size_t cluster_count = active.cluster_count;
		const char* hierarchy_name = options.instanced ? "compressed wide BLAS/TLAS" : "flat BVH";
		if (!options.instanced && active.registered_bvh)
		{
			hierarchy_name = "Compressed BVH4";
		}
#ifndef BOREAL_DEPLOY
		collectStats(settings.mode, options.lod);
#endif
		LOG_INFO("Ray Tracing", "Built {} for revision {} at LOD{} with {} triangles ({} BLAS, {} clusters, {} instances).",
			hierarchy_name, version, static_cast<uint32_t>(options.lod), next_.vertex_count / 3,
			geometry_.blas_builds.size(), cluster_count, geometry_.instances.size());
	}
	if (options.instanced)
	{
		active.wide_draws = std::move(geometry_.wide_draws);
		geometry_.hit_remap.resize(active.wide_instances.size());
		active.local_remap = std::move(geometry_.hit_remap);
	}
	return true;
}

}  // namespace render
