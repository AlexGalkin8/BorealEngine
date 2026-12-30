#include "renderscene.hpp"

#include "interface/renderdevice.h"
#include "debug/modeluploadtimings.hpp"

#include <engine/core/utility/log.h>
#include <engine/core/utility/profiler.h>
#include <engine/scene/foliage.h>
#include <engine/scene/resourcemanager.h>
#include <engine/scene/scene.h>

#include <algorithm>
#include <chrono>
#include <utility>


namespace render {

RenderScene::RenderScene(IRenderDevice& device, ITexture& white)
	: device_(device)
	, environment_cache_(device.getResourceManager())
	, mesh_cache_(device, white)
{}


FenceValue RenderScene::prepareResources(const scene::Scene& scene)
{
	PROFILE_CPU("Prepare scene resources");
#ifndef BOREAL_DEPLOY
	ModelUploadTimings upload_timings;
	ModelUploadTimingScope upload_timing_scope(upload_timings);
	const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
#endif
	{
		PROFILE_CPU("Prepare static mesh resource references");
		scene.prepareStaticMeshResources();
	}
	const FenceValue fence = mesh_cache_.prepareModels(scene);
	if (fence == kInvalidFenceValue) return fence;
	mesh_resources_changed_ |= fence != 0;
#ifndef BOREAL_DEPLOY
	upload_timing_scope.finish();
	if (fence != 0)
	{
		const double milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
		LOG_INFO("Render", "Upload batch for '{}': CPU {:.2f} ms, texture staging {:.2f} ms, recording and submission {:.2f} ms.",
			scene.getName(), milliseconds, upload_timings.texture_staging_ms, upload_timings.texture_submit_ms);
	}
#endif
	return fence;
}


bool RenderScene::hasModelResources(const std::string& path) const
{
	return mesh_cache_.hasFile(path);
}


RenderSceneFrame RenderScene::prepare(const RenderSceneInputs& inputs)
{
	lights_.sun = inputs.scene.getDirectionalLight();
	inputs.scene.collectPointLights(lights_.points);
	lights_.diffuse_ibl = inputs.scene.getDiffuseIblIntensity();
	lights_.shadow_budget = inputs.scene.getPointShadowMapBudget();
	lights_.show_sun_disk = inputs.scene.showsSunDisk() && inputs.scene.hasDirectionalLight();
	RenderSceneFrame frame{ scene_mesh_draws_, { inputs.previous_view_projection, 0, 0 }, lights_ };
#ifndef BOREAL_DEPLOY
	ModelUploadTimings upload_timings;
	ModelUploadTimingScope prepare_timing_scope(upload_timings);
	const std::chrono::steady_clock::time_point prepare_start = std::chrono::steady_clock::now();
#endif
	inputs.scene.prepareStaticMeshResources();
#ifndef BOREAL_DEPLOY
	if (inputs.placement_preview)
	{
		inputs.scene.getResourceManager().prepareActorModels(*inputs.placement_preview);
	}
#endif
	const FenceValue upload_fence = mesh_cache_.prepareModels(inputs.scene);
	if (upload_fence == kInvalidFenceValue) return frame;
#ifndef BOREAL_DEPLOY
	const std::chrono::steady_clock::duration model_prepare_time = std::chrono::steady_clock::now() - prepare_start;
	prepare_timing_scope.finish();
#endif

	const scene::Terrain* terrain = inputs.scene.getTerrain();
#ifndef BOREAL_DEPLOY
	frame.isolated = inputs.isolated_actor != nullptr;
	if (frame.isolated)
	{
		terrain = nullptr;
	}
#endif
	frame.terrain = mesh_cache_.prepareTerrain(
		terrain, inputs.scene.getTerrainMaterial(), inputs.scene.getTerrainCover(), terrain_last_use_);
	const std::shared_ptr<const scene::FoliageLayer>& foliage = inputs.scene.getFoliage();
	frame.foliage = mesh_cache_.prepareFoliage(
		frame.terrain.meshes.empty() ? nullptr : inputs.scene.getTerrainSnapshot(), foliage, foliage_last_use_);

	const auto changes = inputs.scene.getStaticMeshChanges();
	const bool scene_changed = scene_mesh_changes_.lock() != changes;
	const bool terrain_visible = inputs.gbuffer && !frame.terrain.meshes.empty();
	const bool foliage_visible = inputs.gbuffer && frame.foliage.count != 0;
	frame.reset_motion = inputs.reset_motion || scene_changed || terrain_visible != rendered_terrain_last_frame_ || frame.terrain.changed ||
		foliage_visible != rendered_foliage_last_frame_ || frame.foliage.changed;
	if (frame.reset_motion)
	{
		invalidateMotionHistory();
	}

	frame.environment = environment_cache_.getOrCreate(inputs.scene.getEnvironmentPath());
	frame.specular_brdf_lut = environment_cache_.getSpecularBrdfLut();

#ifndef BOREAL_DEPLOY
	ModelUploadTimingScope draw_list_timing_scope(upload_timings);
	const std::chrono::steady_clock::time_point draw_list_start = std::chrono::steady_clock::now();
#endif
	const bool rebuild = scene_changed || cached_scene_mesh_revision_ < changes->layout_revision || mesh_resources_changed_ || upload_fence != 0;
	updateMeshDraws(inputs, changes, rebuild, frame);
	appendTerrainAndFoliage(inputs.scene, frame);
#ifndef BOREAL_DEPLOY
	draw_list_timing_scope.finish();
	if (upload_fence != 0)
	{
		const std::chrono::steady_clock::duration draw_list_time = std::chrono::steady_clock::now() - draw_list_start;
		const double milliseconds = std::chrono::duration<double, std::milli>(model_prepare_time + draw_list_time).count();
		LOG_INFO("Render", "Prepared model resources and draw lists for '{}' in {:.2f} ms.", inputs.scene.getName(), milliseconds);
		LOG_INFO("Render", "Model upload for '{}': texture preparation {:.2f} ms, texture creation {:.2f} ms, "
			"buffer creation {:.2f} ms, buffer upload {:.2f} ms, texture staging {:.2f} ms, recording and submission {:.2f} ms, "
			"synchronous texture wait {:.2f} ms (fence wait {:.2f} ms).", inputs.scene.getName(), upload_timings.texture_preparation_ms,
			upload_timings.texture_creation_ms, upload_timings.buffer_creation_ms,
			upload_timings.buffer_upload_ms, upload_timings.texture_staging_ms, upload_timings.texture_submit_ms,
			upload_timings.texture_wait_ms, upload_timings.fence_wait_ms);
	}
#endif
	frame.transform_updates = mesh_transform_updates_;
	frame.opaque_mesh_count = opaque_mesh_count_;
	frame.snapshot_version = mesh_snapshot_version_;
	frame.instance_version = mesh_instance_version_;
	frame.ray_geometry_version = ray_geometry_version_;
	frame.translucent_version = translucent_version_;
	return frame;
}


void RenderScene::updateMeshDraws(const RenderSceneInputs& inputs, const std::shared_ptr<const scene::StaticMeshChanges>& changes,
	bool rebuild_meshes, RenderSceneFrame& frame)
{
	const uint32_t mesh_frame_index = ++mesh_frame_index_;
	mesh_transform_updates_.clear();
#ifndef BOREAL_DEPLOY
	const auto same_actor = [](const auto& cached, const auto& current)
	{
		return !cached.owner_before(current) && !current.owner_before(cached);
	};
	rebuild_meshes |= cached_editable_meshes_ != inputs.editable_meshes ||
		!same_actor(cached_isolated_actor_, inputs.isolated_actor) || cached_isolated_node_ != inputs.isolated_node ||
		!same_actor(cached_placement_preview_, inputs.placement_preview) ||
		(inputs.placement_preview && cached_preview_revision_ != inputs.placement_preview->getMeshRevision());
#endif
	if (!rebuild_meshes && cached_scene_mesh_revision_ != changes->revision)
	{
		rebuild_meshes = !updateStaticMeshTransforms(*changes, cached_scene_mesh_revision_, mesh_frame_index,
			scene_mesh_transforms_, scene_mesh_draws_, mesh_transform_updates_);
	}
	if (rebuild_meshes)
	{
		PROFILE_CPU("Rebuild scene mesh list");
		ActorWorldTransforms current_transforms;
		const ActorWorldTransforms empty_transforms;
		scene_mesh_draws_ = buildStaticMeshDrawLists(inputs.scene, mesh_cache_,
			mesh_history_valid_ ? scene_mesh_transforms_ : empty_transforms, mesh_frame_index, current_transforms
#ifndef BOREAL_DEPLOY
			, inputs.isolated_actor, inputs.isolated_node, inputs.placement_preview
#endif
		);
		opaque_mesh_count_ = scene_mesh_draws_.opaque.size();
		scene_mesh_transforms_ = std::move(current_transforms);
		scene_mesh_changes_ = changes;
		mesh_resources_changed_ = scene_mesh_draws_.allocation_failed;
		++mesh_snapshot_version_;
#ifndef BOREAL_DEPLOY
		cached_editable_meshes_ = inputs.editable_meshes;
		// Editor gizmos can move static actors too. Keep their BLAS in local space from the first frame.
		if (inputs.editable_meshes)
		{
			for (auto& draw : scene_mesh_draws_.opaque)
			{
				draw.movable = true;
			}
		}
		cached_isolated_actor_ = inputs.isolated_actor;
		cached_isolated_node_ = inputs.isolated_node;
		cached_placement_preview_ = inputs.placement_preview;
		cached_preview_revision_ = inputs.placement_preview ? inputs.placement_preview->getMeshRevision() : 0;
#endif
	}
	cached_scene_mesh_revision_ = changes->revision;
	if (rebuild_meshes || !mesh_transform_updates_.empty())
	{
		++mesh_instance_version_;
	}
	const auto changes_ray_geometry = [&frame](const StaticMeshTransformUpdate& update)
	{
		return !update.translucent && frame.draws.opaque[update.draw_index].mesh.hasRayTracingGeometry();
	};
	if (rebuild_meshes || std::ranges::any_of(mesh_transform_updates_, changes_ray_geometry))
	{
		++ray_geometry_version_;
	}
	if (rebuild_meshes || std::ranges::any_of(mesh_transform_updates_, &StaticMeshTransformUpdate::translucent))
	{
		++translucent_version_;
	}
	frame.motion.frame_index = mesh_frame_index;
	frame.motion.history_valid = mesh_history_valid_ ? 1u : 0u;
}


void RenderScene::appendTerrainAndFoliage(const scene::Scene& scene, const RenderSceneFrame& frame)
{
	if (frame.foliage.count != 0)
	{
		const MotionTransformConstants motion{ frame.motion.previous_view_projection, rendered_foliage_last_frame_ ? 1u : 0u };
		appendFoliageDraws(scene_mesh_draws_.opaque, *scene.getFoliage()->model, mesh_cache_, frame.foliage, motion);
	}
	const MotionTransformConstants terrain_motion = { frame.motion.previous_view_projection, rendered_terrain_last_frame_ ? 1u : 0u };
	scene_mesh_draws_.opaque.reserve(scene_mesh_draws_.opaque.size() + frame.terrain.meshes.size());
	for (const RenderMesh& mesh : frame.terrain.meshes)
	{
		scene_mesh_draws_.opaque.emplace_back(mesh, math::Matrix4x4::identity(), terrain_motion);
	}
}


void RenderScene::endFrame(const RenderSceneFrame& frame, bool gbuffer, FenceValue fence)
{
	mesh_cache_.endFrame(fence);
	if (!frame.terrain.meshes.empty() && fence != 0)
	{
		terrain_last_use_ = fence;
	}
	if (frame.foliage.count != 0 && fence != 0)
	{
		foliage_last_use_ = fence;
	}
	// Terrain and foliage draws belong to the frame, appended after the cached scene meshes.
	while (scene_mesh_draws_.opaque.size() > opaque_mesh_count_)
	{
		scene_mesh_draws_.opaque.pop_back();
	}
	if (gbuffer)
	{
		rendered_terrain_last_frame_ = !frame.terrain.meshes.empty();
		rendered_foliage_last_frame_ = frame.foliage.count != 0;
		mesh_history_valid_ = true;
	}
	else
	{
		invalidateMotionHistory();
	}
}


void RenderScene::invalidateMotionHistory()
{
	rendered_terrain_last_frame_ = false;
	rendered_foliage_last_frame_ = false;
	mesh_history_valid_ = false;
}

}  // namespace render
