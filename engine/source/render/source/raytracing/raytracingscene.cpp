#include "raytracingscene.hpp"
#include "raytracingbuilder.hpp"
#include "raytracingresources.hpp"

#include "interface/commandlist.h"
#include "interface/raytracing.h"
#include "interface/renderdevice.h"
#include "rendermeshcache.hpp"
#include "staticmeshdraw.hpp"

#include <engine/core/utility/log.h>
#include <engine/core/utility/profiler.h>
#include <engine/math/aabb.h>
#include <engine/render/renderer.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <optional>


namespace render {

namespace {

using WideDraw = RayTracingGeometry::WideDraw;

}  // namespace


std::unique_ptr<RayTracingScene> RayTracingScene::create(IRenderDevice& device)
{
	auto tracer = IRayTracing::create(device);
	if (!tracer)
	{
		return nullptr;
	}
	return std::unique_ptr<RayTracingScene>(new RayTracingScene(device, std::move(tracer)));
}


IRayTracing& RayTracingScene::tracer() const
{
	return *tracer_;
}


RayTracingScene::RayTracingScene(IRenderDevice& device, std::unique_ptr<IRayTracing> tracer)
	: device_(device)
	, tracer_(std::move(tracer))
	, scheduling_(tracer_->getRayScheduling())
	, resources_(std::make_unique<RayTracingResources>(device, *tracer_))
{
}


RayTracingScene::~RayTracingScene() = default;


void RayTracingScene::clearGeometry(uint64_t version, ERayTracingGeometryLod lod)
{
	resources_->clear();
	const uint64_t next_version = geometry_.version + 1;
	geometry_ = {};
	geometry_.version = next_version;
	geometry_.history_version = next_version;
	moving_meshes_.clear();
	source_version_ = version;
	geometry_lod_ = lod;
	empty_geometry_ = true;
#ifndef BOREAL_DEPLOY
	bvh_stats_.reset();
#endif
}


bool RayTracingScene::prepare(std::span<const StaticMeshDraw> draws, uint64_t version, ERayTracingGeometryLod lod,
	const ITexture* white_texture, uint64_t mesh_snapshot)
{
	const bool source_changed = version != source_version_ || lod != geometry_lod_ || mesh_snapshot != mesh_snapshot_;
	if (empty_geometry_ && !source_changed)
	{
		return false;
	}
	empty_geometry_ = false;
	const bool instanced = requested_mode_ == ERayTracingBvhMode::kSpatialSharedWide;
	const bool build_bvh = !geometry_.bvh || source_changed ||
		requested_mode_ != previous_requested_mode_ ||
		(instanced && requested_cluster_triangles_ != previous_cluster_triangles_) ||
		(requested_mode_ == ERayTracingBvhMode::kCompressedWide4 && requested_leaf_triangles_ != previous_leaf_triangles_);
	if (!build_bvh && (!white_texture || geometry_.vertices))
	{
		return true;
	}
	if (geometry_.bvh && version != source_version_ && mesh_snapshot && mesh_snapshot == mesh_snapshot_ &&
		requested_mode_ == ERayTracingBvhMode::kSpatialSharedWide && previous_requested_mode_ == requested_mode_ &&
		requested_cluster_triangles_ == previous_cluster_triangles_ && lod == geometry_lod_ && (!white_texture || geometry_.vertices) &&
		updateTransforms(draws, version))
	{
		return true;
	}
	const bool build_instances = build_bvh && instanced;
	bool ready = build_instances && tracer_->getCapabilities().instancing && build(draws, version, lod, white_texture, true, requested_mode_);
	if (!ready && !empty_geometry_)
	{
		ready = build(draws, version, lod, white_texture, build_bvh, instanced ? ERayTracingBvhMode::kFlat : requested_mode_);
		if (ready && build_instances)
		{
			LOG_WARNING("Ray Tracing", "Instanced BVH unavailable for this scene, using the flat hierarchy.");
		}
	}
	if (ready || empty_geometry_)
	{
		mesh_snapshot_ = mesh_snapshot;
	}
	if (ready)
	{
		previous_requested_mode_ = requested_mode_;
		previous_cluster_triangles_ = requested_cluster_triangles_;
		previous_leaf_triangles_ = requested_leaf_triangles_;
	}
	return ready;
}


void RayTracingScene::recordSubmission(FenceValue fence)
{
	resources_->recordSubmission(fence);
}

#ifndef BOREAL_DEPLOY
std::optional<BvhStats> RayTracingScene::getBvhStats() const
{
	if (!bvh_stats_ || !geometry_.bvh)
	{
		return std::nullopt;
	}
	auto stats = *bvh_stats_;
	tracer_->fillBvhStats(*geometry_.bvh, stats);
	return stats;
}
#endif


void RayTracingScene::configure(const RayTracingSettings& settings)
{
	if (scheduling_)
	{
		scheduling_->setCompactionMode(settings.compaction);
		scheduling_->setSortingMode(settings.sorting);
	}
	setBvhMode(settings.bvh_mode, settings.cluster_triangles, settings.leaf_triangles);
}


void RayTracingScene::setBvhMode(ERayTracingBvhMode mode, uint32_t cluster_triangles, uint32_t leaf_triangles)
{
	requested_mode_ = tracer_->getBvhOptimization() ? mode : ERayTracingBvhMode::kFlat;
	requested_cluster_triangles_ = std::clamp(cluster_triangles, kRayTracingClusterTriangleCounts[0],
		kRayTracingClusterTriangleCounts[std::size(kRayTracingClusterTriangleCounts) - 1]);
	requested_leaf_triangles_ = std::ranges::find(kRayTracingLeafTriangleCounts, leaf_triangles) != std::end(kRayTracingLeafTriangleCounts) ?
		leaf_triangles : 1;
}


bool RayTracingScene::updateTransforms(std::span<const StaticMeshDraw> draws, uint64_t version)
{
	PROFILE_CPU("Update ray tracing transforms");
	auto& hierarchy = *resources_->hierarchy();
	if (hierarchy.wide_draws.empty() || hierarchy.registered_bvh != geometry_.bvh ||
		(geometry_.vertices && resources_->surface().surface_offsets.size() != hierarchy.wide_draws.size()))
	{
		return false;
	}

	struct Change
	{
		WideDraw& cached;
		const math::Matrix4x4& world;
		math::AABB bounds;
	};
	std::vector<Change> changes;
	std::vector<RayTracingInstance> instances;
	std::vector<RayTracingSurfaceUpdate> updates;
	instances.reserve(hierarchy.local_remap.size());
	math::AABB bounds;
	size_t index = 0;
	// Compare with the last traced revision. Rendering may have skipped several transform edits.
	for (const StaticMeshDraw& draw : draws)
	{
		const RenderMesh& mesh = draw.mesh;
		if (!mesh.hasRayTracingGeometry())
		{
			continue;
		}
		if (index >= hierarchy.wide_draws.size())
		{
			return false;
		}
		const size_t draw_index = index++;
		WideDraw& cached = hierarchy.wide_draws[draw_index];
		if (cached.mesh != &mesh || cached.mirrored != draw.mirrored || !mesh.vertex_buffer || !mesh.index_buffer ||
			!cached.vertex_id || !cached.index_id || cached.vertex_id != mesh.vertex_buffer->getID() || cached.index_id != mesh.index_buffer->getID())
		{
			return false;
		}
		if (cached.instance != UINT32_MAX)
		{
			instances.push_back({ nullptr, draw.world });
		}
		if (cached.world == draw.world)
		{
			if (cached.world_bounds.isValid())
			{
				bounds.expand(cached.world_bounds);
			}
			continue;
		}

		// A world-space cluster cannot be moved as a unit. Promote the mesh on the full build path.
		if (cached.instance == UINT32_MAX || !RayTracingGeometry::isValidInstanceTransform(draw.world))
		{
			return false;
		}
		const math::AABB local = math::AABB::fromCenterExtent(mesh.bounds_center, mesh.bounds_half_extents);
		const math::AABB world = math::transformBounds(local, draw.world);
		if (!world.isValid() || !std::isfinite(world.size().lengthSq()))
		{
			return false;
		}
		changes.push_back({ cached, draw.world, world });
		bounds.expand(world);
		if (geometry_.vertices)
		{
			static_assert(offsetof(asset::LoadedMeshData::Vertex, position) == 0);
			if (mesh.vertex_stride != sizeof(asset::LoadedMeshData::Vertex) ||
				mesh.source_geometry->vertices.size() > mesh.vertex_buffer->getDesc().size / mesh.vertex_stride)
			{
				return false;
			}
			updates.push_back({ mesh.vertex_buffer, mesh.vertex_stride, resources_->surface().surface_offsets[draw_index], cached.instance });
		}
	}
	if (index != hierarchy.wide_draws.size() || instances.size() != hierarchy.local_remap.size())
	{
		return false;
	}
	if (changes.empty())
	{
		// Edits can cancel one another while ray tracing is disabled.
		source_version_ = version;
		return true;
	}

	std::optional<RayTracingSurfaceUpdates> surfaces;
	if (!updates.empty())
	{
		surfaces.emplace(*geometry_.vertices, *geometry_.triangles, *geometry_.materials, std::span<const RayTracingSurfaceUpdate>(updates));
	}
	ICommandList& commands = device_.acquireCommandList(ECommandListType::kDirect, "Update compressed wide TLAS");
	const bool ready = tracer_->updateTLAS(commands, *geometry_.bvh, instances, hierarchy.local_remap, surfaces ? &*surfaces : nullptr);
	device_.submitCommandList(commands);
	if (!ready)
	{
		return false;
	}
	for (const Change& change : changes)
	{
		change.cached.world = change.world;
		change.cached.world_bounds = change.bounds;
	}
	geometry_.bounds = bounds;
	geometry_.trace_distance = std::sqrt(bounds.size().lengthSq());
	if (scheduling_)
	{
		scheduling_->setSortingBounds(bounds);
	}
	source_version_ = version;
	++geometry_.version;
#ifndef BOREAL_DEPLOY
	bvh_stats_->revision = geometry_.version;
	bvh_stats_->build_scratch = {};
#endif
	LOG_INFO("Ray Tracing", "Updated compressed wide TLAS for revision {} ({} BLAS reused, {} moved, {} GPU surface updates).",
		version, hierarchy.mesh_blas.size() + hierarchy.cluster_count, changes.size(), updates.size());
	return true;
}


bool RayTracingScene::build(std::span<const StaticMeshDraw> draws, uint64_t version, ERayTracingGeometryLod lod,
	const ITexture* white_texture, bool build_bvh, ERayTracingBvhMode mode)
{
	PROFILE_CPU("Prepare ray tracing scene");
	const bool instanced = build_bvh && mode == ERayTracingBvhMode::kSpatialSharedWide;
	const RayTracingGeometry::Options options{ lod, white_texture, build_bvh, instanced, requested_mode_ == ERayTracingBvhMode::kSpatialSharedWide };
	auto prepared = RayTracingGeometry::build(draws, options, moving_meshes_);
	if (!prepared)
	{
		return false;
	}

	if (prepared->vertices.empty())
	{
		// No traceable triangles remain after material and degenerate triangle filtering.
		clearGeometry(version, lod);
		return false;
	}

	const auto vertex_count = static_cast<uint32_t>(prepared->vertices.size());
	// A late material upload must follow the same primitive order as the current hierarchy.
	if (!build_bvh && vertex_count != geometry_.vertex_count)
	{
		return false;
	}

	RayTracingSceneGeometry next;
	// The history revision also changes when the hierarchy uses a different LOD.
	next.version = geometry_.version + (build_bvh ? 1 : 0);
	next.history_version = build_bvh ? next.version : geometry_.history_version;
	next.vertex_count = vertex_count;
	next.bounds = prepared->bounds;
	next.trace_distance = std::sqrt(prepared->bounds.size().lengthSq());
	next.bvh = geometry_.bvh;
	const bool allow_reuse = previous_requested_mode_ == mode && geometry_lod_ == lod &&
		previous_cluster_triangles_ == requested_cluster_triangles_;
	RayTracingBuilder builder(device_, *tracer_, *resources_, *prepared, next);
	if (!builder.build(options, { mode, requested_cluster_triangles_, requested_leaf_triangles_, allow_reuse }, version))
	{
		return false;
	}
	if (build_bvh)
	{
		moving_meshes_ = std::move(prepared->moving_meshes);
#ifndef BOREAL_DEPLOY
		if (builder.stats())
		{
			bvh_stats_ = builder.stats();
		}
		else if (bvh_stats_)
		{
			bvh_stats_->revision = next.version;
			bvh_stats_->build_scratch = {};
		}
#endif
	}
	geometry_ = std::move(next);
	if (scheduling_)
	{
		scheduling_->setSortingBounds(geometry_.bounds);
	}
	source_version_ = version;
	geometry_lod_ = lod;
	return true;
}

}  // namespace render
