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


std::unique_ptr<RayTracingScene> RayTracingScene::create(IRenderDevice& device, RayTracingSelection* selection)
{
	auto tracer = IRayTracing::create(device, selection);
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


void RayTracingScene::clearGeometry()
{
	resources_->clear();
	const uint64_t next_version = geometry_.version + 1;
	geometry_ = {};
	geometry_.version = next_version;
	geometry_.history_version = next_version;
	moving_meshes_.clear();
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
	const auto capabilities = tracer_->getCapabilities();
	const bool native = capabilities.native_blas_alignment != 0;
	const bool wide = requested_mode_ == ERayTracingBvhMode::kSpatialSharedWide;
	const bool layout_changed = !native && (requested_mode_ != previous_requested_mode_ ||
		(wide && requested_cluster_triangles_ != previous_cluster_triangles_) ||
		(requested_mode_ == ERayTracingBvhMode::kCompressedWide4 && requested_leaf_triangles_ != previous_leaf_triangles_));
	const bool build_bvh = !geometry_.bvh || source_changed || layout_changed;
	if (!build_bvh && (!white_texture || geometry_.vertices))
	{
		return true;
	}
	if (geometry_.bvh && version != source_version_ && mesh_snapshot && mesh_snapshot == mesh_snapshot_ &&
		(native || wide) && !layout_changed && lod == geometry_lod_ && (native || !white_texture || geometry_.vertices) &&
		updateTransforms(draws, version))
	{
		// First material use can coincide with a TLAS refit after a sky-only frame.
		return !white_texture || geometry_.vertices || build(draws, version, lod, white_texture, false, requested_mode_);
	}
	// A native query cannot traverse a flat BLAS. Only the software backend can fall back to that layout.
	const bool can_build = !build_bvh || !wide || capabilities.instancing;
	bool ready = can_build && build(draws, version, lod, white_texture, build_bvh, requested_mode_);
	if (!ready && !empty_geometry_ && !native && wide && build_bvh)
	{
		ready = build(draws, version, lod, white_texture, true, ERayTracingBvhMode::kFlat);
		if (ready)
		{
			LOG_WARNING("Ray Tracing", "Instanced BVH unavailable for this scene, using the flat hierarchy.");
		}
	}
	if (ready || empty_geometry_)
	{
		mesh_snapshot_ = mesh_snapshot;
	}
	else if (geometry_.bvh && mesh_snapshot != mesh_snapshot_)
	{
		// A replacement may not fit alongside the old snapshot. Retire it and retry on the next frame.
		// A failed allocation is not an empty scene and must not suppress the retry.
		clearGeometry();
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
		(hierarchy.native_blas && hierarchy.native_blas_offsets.size() != hierarchy.local_remap.size()) ||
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
			if (cached.instance != instances.size() || cached.instance >= hierarchy.local_remap.size()) return false;
			const auto& remap = hierarchy.local_remap[cached.instance];
			const size_t offset = hierarchy.native_blas ? hierarchy.native_blas_offsets[cached.instance] : 0;
			instances.push_back({ hierarchy.native_blas, draw.world, remap.triangle_count, offset });
		}
		if (cached.world == draw.world)
		{
			if (cached.world_bounds.isValid())
			{
				bounds.expand(cached.world_bounds);
			}
			continue;
		}

		if (!RayTracingGeometry::isValidInstanceTransform(draw.world) || (hierarchy.native_blas && !cached.canPreserveTopology(draw.world)))
		{
			return false;
		}
		if (cached.instance == UINT32_MAX)
		{
			// A native draw with no surviving triangles is still empty. A software world cluster needs promotion.
			if (hierarchy.native_blas) continue;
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
	const char* label = hierarchy.native_blas ? "Update DXR TLAS" : "Update compressed wide TLAS";
	ICommandList* commands = device_.acquireCommandList(ECommandListType::kDirect, label);
	if (!commands) return false;
	const bool ready = tracer_->updateTLAS(*commands, *geometry_.bvh, instances, hierarchy.local_remap, surfaces ? &*surfaces : nullptr);
	if (!device_.submitCommandList(*commands) || !ready)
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
	return true;
}


bool RayTracingScene::build(std::span<const StaticMeshDraw> draws, uint64_t version, ERayTracingGeometryLod lod,
	const ITexture* white_texture, bool build_bvh, ERayTracingBvhMode mode)
{
	PROFILE_CPU("Prepare ray tracing scene");
	if (device_.hasSubmissionFailure()) return false;
	const bool native = tracer_->getCapabilities().native_blas_alignment != 0;
	const bool instanced = build_bvh && (native || mode == ERayTracingBvhMode::kSpatialSharedWide);
	const bool track_offsets = native || requested_mode_ == ERayTracingBvhMode::kSpatialSharedWide;
	const RayTracingGeometry::Options options{ lod, white_texture, build_bvh, instanced, track_offsets, native };
	auto prepared = RayTracingGeometry::build(draws, options, moving_meshes_);
	if (!prepared)
	{
		return false;
	}

	if (prepared->vertices.empty())
	{
		// No traceable triangles remain after material and degenerate triangle filtering.
		clearGeometry();
		source_version_ = version;
		geometry_lod_ = lod;
		empty_geometry_ = true;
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
