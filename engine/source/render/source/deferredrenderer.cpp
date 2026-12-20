#include "deferredrenderer.hpp"

#include "pointlightorder.hpp"
#include "rendermeshcache.hpp"
#include "modeluploadtimings.hpp"
#include "deferredrenderformats.hpp"

#include "frametargetresize.hpp"
#include "pipelinestatemanager.hpp"
#include "environmentlightingcache.hpp"
#include "passes/deferredlightingpass.hpp"
#include "passes/gpumeshcullingpass.hpp"
#include "passes/ambientocclusionpass.hpp"
#include "passes/shadows/directionalshadowpass.hpp"
#include "passes/shadows/pointshadowpass.hpp"
#include "passes/gi/pointreflectiveshadowmappass.hpp"
#include "passes/skypass.hpp"
#include "passes/postprocesspass.hpp"
#include "passes/gi/screenspaceglobalilluminationpass.hpp"
#include "passes/gi/softwaregipass.hpp"
#include "passes/gi/radeonraysscene.hpp"
#include "passes/screenspacereflectionspass.hpp"
#include "passes/screenspacedepthpyramid.hpp"

#include "interface/d3d12/d3d12radeonrays.hpp"
#include "interface/gpuresourcemanager.h"

#include <engine/scene/scene.h>
#include <engine/scene/camera.h>
#include <engine/scene/foliage.h>
#include <engine/scene/resourcemanager.h>
#include <engine/core/utility/assert.h>
#include <engine/core/utility/log.h>
#include <engine/core/utility/profiler.h>

#include "interface/pipelinestate.hpp"
#include "interface/renderdevice.h"
#include "interface/commandlist.h"
#include "interface/texture.h"
#include "interface/buffer.h"

#include <algorithm>
#include <chrono>
#include <cmath>


namespace render {

std::unique_ptr<DeferredRenderer> DeferredRenderer::create(IRenderDevice& render_device, const RenderSettings& render_settings)
{
	std::unique_ptr<DeferredRenderer> deferred_renderer(new DeferredRenderer(render_device, render_settings));
	if (!deferred_renderer->initPipelineStates())
	{
		return nullptr;
	}

	IPipelineStateManager& pipeline_state_manager = deferred_renderer->pipeline_state_manager_;
	deferred_renderer->ambient_occlusion_pass_ = IAmbientOcclusionPass::create(render_device, pipeline_state_manager,
		render_settings.ambient_occlusion);
	if (!deferred_renderer->ambient_occlusion_pass_)
	{
		return nullptr;
	}
	deferred_renderer->deferred_lighting_pass_ = DeferredLightingPass::create(render_device, pipeline_state_manager);
	if (!deferred_renderer->deferred_lighting_pass_)
	{
		return nullptr;
	}
	deferred_renderer->global_illumination_pass_ = ScreenSpaceGlobalIlluminationPass::create(render_device, pipeline_state_manager);
	if (!deferred_renderer->global_illumination_pass_)
	{
		return nullptr;
	}
	deferred_renderer->sky_pass_ = ISkyPass::create(render_device, pipeline_state_manager);
	if (!deferred_renderer->sky_pass_)
	{
		return nullptr;
	}
	deferred_renderer->screen_space_reflections_pass_ = ScreenSpaceReflectionsPass::create(render_device, pipeline_state_manager);
	if (!deferred_renderer->screen_space_reflections_pass_)
	{
		return nullptr;
	}
	deferred_renderer->forward_translucency_pass_ = ForwardTranslucencyPass::create(render_device, pipeline_state_manager);
	if (!deferred_renderer->forward_translucency_pass_)
	{
		return nullptr;
	}
	deferred_renderer->postprocess_pass_ = PostprocessPass::create(render_device, pipeline_state_manager, render_settings.taa_implementation);
	if (!deferred_renderer->postprocess_pass_)
	{
		return nullptr;
	}
	deferred_renderer->directional_shadow_pass_ = DirectionalShadowPass::create(render_device, pipeline_state_manager);
	if (!deferred_renderer->directional_shadow_pass_)
	{
		return nullptr;
	}
	deferred_renderer->point_shadow_pass_ = PointShadowPass::create(render_device, pipeline_state_manager);
	if (!deferred_renderer->point_shadow_pass_)
	{
		return nullptr;
	}

	deferred_renderer->point_rsm_pass_ = PointReflectiveShadowMapPass::create(render_device, pipeline_state_manager);
	if (!deferred_renderer->point_rsm_pass_)
	{
		return nullptr;
	}

	if (!deferred_renderer->initTextures())
	{
		LOG_ERROR("DeferredRenderer", "Failed to allocate initial textures for {}x{}.", render_settings.render_width, render_settings.render_height);
		return nullptr;
	}
	GpuResourceManager& resource_manager = render_device.getResourceManager();
	deferred_renderer->render_mesh_cache_ = std::make_unique<RenderMeshCache>(render_device, *deferred_renderer->default_white_texture_);
	deferred_renderer->environment_lighting_cache_ = std::make_unique<EnvironmentLightingCache>(resource_manager);

	return deferred_renderer;
}


void DeferredRenderer::render(const scene::Scene& scene, const scene::Camera& scene_camera, ITexture& output_target, ERenderOutput output,
	float delta_seconds)
{
	PROFILE_CPU("Deferred renderer");
	PROFILE_GPU_TIMING_FRAME();
	ITexture& depth_texture = *depth_texture_;
	const RenderPassSettings& passes = render_settings_.passes;
	if (radeon_rays_scene_)
	{
		radeon_rays_scene_->tracer().setCompactionMode(passes.ray_compaction, passes.reuse_shadow_visibility);
		radeon_rays_scene_->tracer().setSortingMode(passes.ray_sorting);
		radeon_rays_scene_->tracer().setPruneWidePending(passes.ray_tracing_prune_pending);
		radeon_rays_scene_->setBvhMode(passes.ray_tracing_bvh_mode, passes.ray_tracing_cluster_triangles, passes.ray_tracing_leaf_triangles);
	}
#ifndef BOREAL_DEPLOY
	++ray_trace_frame_;
	if (radeon_rays_scene_)
	{
		radeon_rays_scene_->tracer().beginStats(ray_trace_stats_enabled_, ray_trace_frame_, bvh_traversal_stats_enabled_);
	}
	ModelUploadTimings upload_timings;
	ModelUploadTimingScope prepare_timing_scope(upload_timings);
	const std::chrono::steady_clock::time_point prepare_start = std::chrono::steady_clock::now();
#endif
	scene.prepareStaticMeshResources();
#ifndef BOREAL_DEPLOY
	if (placement_preview_)
	{
		scene.getResourceManager().prepareActorModels(*placement_preview_);
	}
#endif
	const FenceValue upload_fence = render_mesh_cache_->prepareModels(scene.getResourceManager());
#ifndef BOREAL_DEPLOY
	const std::chrono::steady_clock::duration model_prepare_time = std::chrono::steady_clock::now() - prepare_start;
	prepare_timing_scope.finish();
#endif

	const scene::Terrain* terrain = scene.getTerrain();
	bool rendering_isolated_actor = false;
#ifndef BOREAL_DEPLOY
	const auto isolated_actor = isolated_actor_.lock();
	rendering_isolated_actor = isolated_actor != nullptr;
	if (rendering_isolated_actor)
	{
		terrain = nullptr;
	}
#endif
	const TerrainMeshes terrain_draws = render_mesh_cache_->prepareTerrain(
		terrain, scene.getTerrainMaterial(), scene.getTerrainCover(), render_device_, terrain_last_use_);
	const std::shared_ptr<const scene::FoliageLayer>& foliage = scene.getFoliage();
	const FoliageInstances foliage_instances = render_mesh_cache_->prepareFoliage(
		terrain_draws.meshes.empty() ? nullptr : scene.getTerrainSnapshot(), foliage, foliage_last_use_);
	const bool render_terrain_in_gbuffer = passes.gbuffer && !terrain_draws.meshes.empty();
	const bool render_foliage_in_gbuffer = passes.gbuffer && foliage_instances.count != 0;
	const bool use_jitter = passes.taa_jitter && PostprocessPass::isTaaActive(render_settings_.debug_view, passes);
	if (use_jitter != used_taa_jitter_ || render_terrain_in_gbuffer != rendered_terrain_last_frame_ || terrain_draws.changed ||
		render_foliage_in_gbuffer != rendered_foliage_last_frame_ || foliage_instances.changed)
	{
		invalidateMotionHistory();
		used_taa_jitter_ = use_jitter;
	}

	scene::Camera jittered_camera = scene_camera;
	const math::Vector2 jitter_pixels = use_jitter ? postprocess_pass_->getTaaJitterPixels() : math::Vector2{};
	if (use_jitter)
	{
		jittered_camera.setProjectionJitter({
			2.0f * jitter_pixels.x / static_cast<float>(render_settings_.render_width),
			-2.0f * jitter_pixels.y / static_cast<float>(render_settings_.render_height)
			});
	}
	const scene::Camera& camera = use_jitter ? jittered_camera : scene_camera;

	const EnvironmentTextures environment = environment_lighting_cache_->getOrCreate(scene.getEnvironmentPath());
	const ITexture* specular_brdf_lut = environment_lighting_cache_->getSpecularBrdfLut();
	const EDebugRenderView output_view = render_settings_.debug_view;
#ifndef BOREAL_DEPLOY
	const bool show_reflection_sources = output_view == EDebugRenderView::kReflectionSources;
	const bool show_software_specular = output_view == EDebugRenderView::kSoftwareSpecularContribution;
#else
	constexpr bool show_reflection_sources = false;
	constexpr bool show_software_specular = false;
#endif
	const bool show_reflection_debug = show_reflection_sources || show_software_specular;
	const EDebugRenderView debug_view = show_reflection_debug ? EDebugRenderView::kFinal : output_view;
	const bool show_ssgi_raw = debug_view == EDebugRenderView::kSsgiRaw;
	const bool show_rsm_history = debug_view == EDebugRenderView::kRsmHistoryLength;
	const bool show_rsm_gather = debug_view == EDebugRenderView::kRsmGather || show_rsm_history;
	const bool show_rsm = show_rsm_gather || debug_view == EDebugRenderView::kRsmIndirect;
	const bool show_software_gi_probes = debug_view == EDebugRenderView::kSoftwareGiProbes;
	const bool show_gi_sky = debug_view == EDebugRenderView::kSoftwareGiSkyBounce;
	const bool show_indirect = show_ssgi_raw || show_rsm || show_software_gi_probes || show_gi_sky ||
		debug_view == EDebugRenderView::kIndirectOnly;
	const bool isolate_lighting = show_indirect || debug_view == EDebugRenderView::kDirectOnly || debug_view == EDebugRenderView::kDiffuseIblOnly;
	const bool use_indirect = passes.global_illumination && passes.deferred_lighting && passes.gbuffer &&
		(show_indirect || debug_view == EDebugRenderView::kFinal || debug_view == EDebugRenderView::kLightingHDR);
	const bool can_composite_reflections = passes.deferred_lighting && passes.gbuffer && specular_brdf_lut &&
		render_settings_.lighting_model == ELightingModel::kPBR && debug_view == EDebugRenderView::kFinal;
	bool composite_ssr = passes.screen_space_reflections && can_composite_reflections;
	const bool use_software_specular = passes.software_specular_reflections && can_composite_reflections && environment.radiance &&
		!rendering_isolated_actor;
#ifndef BOREAL_DEPLOY
	ModelUploadTimingScope draw_list_timing_scope(upload_timings);
	const std::chrono::steady_clock::time_point draw_list_start = std::chrono::steady_clock::now();
#endif
	const std::shared_ptr<const scene::StaticMeshChanges> mesh_changes = scene.getStaticMeshChanges();
	const bool scene_changed = scene_mesh_changes_.lock() != mesh_changes;
	const uint32_t mesh_frame_index = ++mesh_frame_index_;
	mesh_transform_updates_.clear();
	if (scene_changed)
	{
		invalidateMotionHistory();
	}
	bool rebuild_meshes = scene_changed || cached_scene_mesh_revision_ < mesh_changes->layout_revision ||
		mesh_resources_changed_ || upload_fence != 0;
#ifndef BOREAL_DEPLOY
	const auto same_actor = [](const auto& cached, const auto& current)
	{
		return !cached.owner_before(current) && !current.owner_before(cached);
	};
	rebuild_meshes |= !same_actor(cached_isolated_actor_, isolated_actor) || cached_isolated_node_ != isolated_node_ ||
		!same_actor(cached_placement_preview_, placement_preview_) ||
		(placement_preview_ && cached_preview_revision_ != placement_preview_->getMeshRevision());
#endif
	if (!rebuild_meshes && cached_scene_mesh_revision_ != mesh_changes->revision)
	{
		rebuild_meshes = !updateStaticMeshTransforms(*mesh_changes, cached_scene_mesh_revision_, mesh_frame_index,
			scene_mesh_transforms_, scene_mesh_draws_, mesh_transform_updates_);
	}
	if (rebuild_meshes)
	{
		PROFILE_CPU("Rebuild scene mesh list");
		ActorWorldTransforms current_transforms;
		const ActorWorldTransforms empty_transforms;
		scene_mesh_draws_ = buildStaticMeshDrawLists(scene, *render_mesh_cache_,
			mesh_history_valid_ ? scene_mesh_transforms_ : empty_transforms, mesh_frame_index, current_transforms
#ifndef BOREAL_DEPLOY
			, isolated_actor, isolated_node_, placement_preview_
#endif
		);
		opaque_mesh_count_ = scene_mesh_draws_.opaque.size();
		scene_mesh_transforms_ = std::move(current_transforms);
		scene_mesh_changes_ = mesh_changes;
		mesh_resources_changed_ = scene_mesh_draws_.allocation_failed;
		++mesh_snapshot_version_;
#ifndef BOREAL_DEPLOY
		cached_isolated_actor_ = isolated_actor;
		cached_isolated_node_ = isolated_node_;
		cached_placement_preview_ = placement_preview_;
		cached_preview_revision_ = placement_preview_ ? placement_preview_->getMeshRevision() : 0;
#endif
	}
	cached_scene_mesh_revision_ = mesh_changes->revision;
	StaticMeshDrawLists& draws = scene_mesh_draws_;
	if (rebuild_meshes || !mesh_transform_updates_.empty())
	{
		++mesh_instance_version_;
	}
	const auto changes_ray_geometry = [&draws](const StaticMeshTransformUpdate& update)
	{
		return !update.translucent && draws.opaque[update.draw_index].mesh.hasRayTracingGeometry();
	};
	if (rebuild_meshes || std::ranges::any_of(mesh_transform_updates_, changes_ray_geometry))
	{
		++ray_geometry_version_;
	}
	if (rebuild_meshes || std::ranges::any_of(mesh_transform_updates_, &StaticMeshTransformUpdate::translucent))
	{
		++translucent_version_;
	}
	const MeshMotionFrame motion_frame{ previous_view_projection_, mesh_frame_index, mesh_history_valid_ ? 1u : 0u };
	const size_t mesh_instance_count = opaque_mesh_count_;
	if (foliage_instances.count != 0)
	{
		const MotionTransformConstants motion{ previous_view_projection_, rendered_foliage_last_frame_ ? 1u : 0u };
		appendFoliageDraws(draws.opaque, *foliage->model, *render_mesh_cache_, foliage_instances, motion);
	}
	const MotionTransformConstants terrain_motion = { previous_view_projection_, rendered_terrain_last_frame_ ? 1u : 0u };
	draws.opaque.reserve(draws.opaque.size() + terrain_draws.meshes.size());
	for (const RenderMesh& mesh : terrain_draws.meshes)
	{
		draws.opaque.emplace_back(mesh, math::Matrix4x4::identity(), terrain_motion);
	}
#ifndef BOREAL_DEPLOY
	draw_list_timing_scope.finish();
	if (upload_fence != 0)
	{
		const std::chrono::steady_clock::duration draw_list_time = std::chrono::steady_clock::now() - draw_list_start;
		const double milliseconds = std::chrono::duration<double, std::milli>(model_prepare_time + draw_list_time).count();
		LOG_INFO("Render", "Prepared model resources and draw lists for '{}' in {:.2f} ms.", scene.getName(), milliseconds);
		LOG_INFO("Render", "Model upload for '{}': texture preparation {:.2f} ms, texture creation {:.2f} ms, "
			"buffer creation {:.2f} ms, buffer upload {:.2f} ms, texture staging {:.2f} ms, recording and submission {:.2f} ms, "
			"synchronous texture wait {:.2f} ms (fence wait {:.2f} ms).", scene.getName(), upload_timings.texture_preparation_ms,
			upload_timings.texture_creation_ms, upload_timings.buffer_creation_ms,
			upload_timings.buffer_upload_ms, upload_timings.texture_staging_ms, upload_timings.texture_submit_ms,
			upload_timings.texture_wait_ms, upload_timings.fence_wait_ms);
	}
#endif
	const math::Matrix4x4& view_projection = camera.getViewProjectionMatrix();
	const math::Matrix4x4& view = camera.getViewMatrix();
	const math::Matrix4x4& projection = camera.getProjectionMatrix();
	const float projection_scale_x = std::abs(projection.m00) * static_cast<float>(depth_texture_->getWidth());
	const float projection_scale_y = std::abs(projection.m11) * static_cast<float>(depth_texture_->getHeight());
	const MeshLodView lod_view{ { view.m20, view.m21, view.m22, view.m23 }, 0.5f * std::max(projection_scale_x, projection_scale_y),
		camera.getNearPlane() };

	const std::span<const StaticMeshDraw> opaque = draws.opaque;
	const bool use_gpu_culling = gpu_mesh_culling_pass_ && passes.gpu_mesh_culling &&
		(passes.depth_prepass || passes.gbuffer || (passes.forward_translucency && !draws.translucent.empty()));
#ifndef BOREAL_DEPLOY
	if (gpu_mesh_culling_pass_ && !use_gpu_culling)
	{
		gpu_mesh_culling_pass_->resetStats();
	}
#endif
	const GpuMeshDrawSettings draw_settings{
		.sort_depth = passes.gpu_sorting && (passes.depth_prepass || passes.gbuffer),
		.batch_depth = passes.depth_prepass,
		.batch_gbuffer = passes.gbuffer && gpu_mesh_pipelines_.batched_gbuffer.variants[0],
	};
	const auto culling_output = use_gpu_culling ? gpu_mesh_culling_pass_->execute(opaque.first(mesh_instance_count), draws.translucent,
		view_projection, lod_view, motion_frame, mesh_snapshot_version_, mesh_instance_version_, mesh_transform_updates_, draw_settings,
		*default_white_texture_)
		: std::nullopt;
	const GpuMeshCullingOutput* gpu_meshes = culling_output ? &*culling_output : nullptr;
	const std::span<const StaticMeshDraw> camera_draws = gpu_meshes ? opaque.subspan(mesh_instance_count) : opaque;
	if (passes.depth_prepass)
	{
		depthPrepass(camera_draws, view_projection, gpu_meshes, lod_view);
	}
	std::optional<GpuMeshCullingOutput> occlusion_output;
	if (gpu_meshes && passes.depth_prepass && passes.gbuffer && passes.gpu_occlusion_culling)
	{
		if (!occlusion_depth_pyramid_initialized_)
		{
			occlusion_depth_pyramid_ = ScreenSpaceDepthPyramid::create(render_device_, true);
			occlusion_depth_pyramid_initialized_ = true;
		}
		const ITexture* hierarchy = occlusion_depth_pyramid_
			? occlusion_depth_pyramid_->execute(depth_texture, "GPU occlusion depth hierarchy") : nullptr;
		if (hierarchy)
		{
			const auto filtered = gpu_mesh_culling_pass_->execute(opaque.first(mesh_instance_count), draws.translucent,
				view_projection, lod_view, motion_frame, mesh_snapshot_version_, mesh_instance_version_, mesh_transform_updates_,
				draw_settings, *default_white_texture_, hierarchy);
			if (filtered)
			{
				occlusion_output.emplace(*filtered);
				gpu_meshes = &*occlusion_output;
			}
		}
	}
	const size_t terrain_count = terrain_draws.meshes.size();
	gBufferPass(camera_draws.first(camera_draws.size() - terrain_count), camera_draws.last(terrain_count),
		terrain_draws, view_projection, gpu_meshes, motion_frame, lod_view);
#ifndef BOREAL_DEPLOY
	if (pick_x_ != UINT32_MAX && passes.gbuffer)
	{
		pickMesh(scene, draws.opaque, view_projection, lod_view);
	}
#endif

	const std::vector<scene::PointLight>& point_lights = scene.getPointLights();
	const scene::DirectionalLight& sun = scene.getDirectionalLight();
	bool use_software_gi = false;
	bool software_gi_scene_ready = false;
	SoftwareGiLights software_gi_lights;
	const bool trace_software_gi_pixels = (passes.software_gi_trace_pixels || show_gi_sky) && !show_software_gi_probes;
	const SoftwareGiSky software_gi_sky{
		(trace_software_gi_pixels && (passes.software_gi_sky_bounce || show_gi_sky)) ? environment.radiance : nullptr,
		scene.getDiffuseIblIntensity(), show_gi_sky
	};
	const bool wants_software_gi = (passes.software_gi || show_software_gi_probes || show_gi_sky) && use_indirect &&
		!show_rsm && !show_ssgi_raw && !rendering_isolated_actor && render_settings_.lighting_model == ELightingModel::kPBR;
	if (wants_software_gi || use_software_specular)
	{
		const auto light = std::ranges::find_if(point_lights, isPointLightActive);
		software_gi_lights = SoftwareGiPass::makeLights(light != point_lights.end() ? &*light : nullptr, sun, passes.directional_shadows);
		const bool prepare_diffuse_gi = wants_software_gi && (software_gi_lights.active() || software_gi_sky.active() || show_gi_sky);
		if (prepare_diffuse_gi || use_software_specular)
		{
			if (!software_gi_initialized_)
			{
				if (auto* ray_scene = getRadeonRaysScene())
				{
					software_gi_pass_ = SoftwareGiPass::create(render_device_, pipeline_state_manager_, *default_white_texture_, *ray_scene);
				}
				software_gi_initialized_ = true;
			}
			software_gi_scene_ready = software_gi_pass_ &&
				software_gi_pass_->prepareScene(opaque.first(mesh_instance_count), ray_geometry_version_, mesh_snapshot_version_,
					passes.ray_tracing_geometry_lod);
			use_software_gi = prepare_diffuse_gi && software_gi_scene_ready &&
				software_gi_pass_->prepareDiffuse(software_gi_lights, passes.software_gi_rays_per_probe, trace_software_gi_pixels);
		}
	}
	const bool trace_software_specular = use_software_specular && software_gi_scene_ready;
	const bool output_reflection_inputs = composite_ssr || trace_software_specular || (show_reflection_sources && can_composite_reflections);
	if (software_gi_pass_ && !(use_software_gi && trace_software_gi_pixels))
	{
		software_gi_pass_->invalidatePixelHistory();
	}
	const bool capture_point_rsm = use_indirect && !use_software_gi && !show_software_gi_probes && !show_gi_sky && passes.point_light_rsm && !show_ssgi_raw &&
		(!show_rsm_history || !passes.point_rsm_full_resolution) && render_settings_.lighting_model == ELightingModel::kPBR;
	const bool use_point_shadows = passes.point_shadows && (passes.point_shadow_strength_percent > 0 || capture_point_rsm) &&
		passes.deferred_lighting && passes.gbuffer && debug_view != EDebugRenderView::kDiffuseIblOnly;
	if (use_point_shadows)
	{
		buildPointLightOrder(point_lights, camera.getPosition(), point_shadow_order_, true);
	}
	const uint32_t rsm_budget = capture_point_rsm ? std::clamp(passes.point_rsm_light_count, 1u, kMaxPointRsmLights) : 0u;
	const bool sun_casts_shadows =
		passes.directional_shadows && sun.enabled && sun.intensity > 0.0f && sun.direction_to_light.lengthSq() > 0.0f;
	const uint32_t point_shadow_budget = scene.getPointShadowMapBudget();
	const size_t point_shadow_count = std::min<size_t>(point_shadow_budget, point_shadow_order_.size());
	const bool cull_cascades = sun_casts_shadows && std::min(sun.cascade_shadow_distance, camera.getFarPlane()) > camera.getNearPlane()
		&& directional_shadow_pass_->supportsCascadeCulling();
	const ShadowDrawBatchView shadow_batch = sun_casts_shadows || (use_point_shadows && point_shadow_count > rsm_budget)
		? shadow_draw_batch_.prepare(opaque.first(mesh_instance_count), mesh_instance_version_, cull_cascades) : ShadowDrawBatchView{};
	// Reflection previews sample opaque lighting. Other views may need to keep shadows for translucent receivers.
	const bool show_reflection_color = debug_view == EDebugRenderView::kScreenSpaceReflectionColor;
	const bool draw_translucency = passes.forward_translucency && !show_reflection_color && !show_reflection_debug &&
		!isolate_lighting && !draws.translucent.empty();
	const bool show_shadow_map = passes.directional_shadows && render_settings_.debug_view == EDebugRenderView::kShadowMap;
	const TranslucentShadowReceivers translucent_receivers{
		gpu_meshes ? &gpu_meshes->transforms : nullptr,
		gpu_meshes ? gpu_meshes->opaque_count : 0u,
		draw_translucency ? static_cast<uint32_t>(draws.translucent.size()) : 0u
	};
	const bool has_shadow = passes.directional_shadows && directional_shadow_pass_->execute(
		sun, camera, depth_texture, *gbuffer_normal_, show_shadow_map, passes.gbuffer, draws.opaque, shadow_batch, translucent_receivers);

	const PointShadowOutput point_shadows = use_point_shadows
		? point_shadow_pass_->execute(point_lights, point_shadow_order_, draws.opaque, point_shadow_budget, rsm_budget, shadow_batch)
		: PointShadowOutput{};
	const std::span<const PointReflectiveShadowMap> reflective_maps(point_shadows.reflective_maps.data(), point_shadows.reflective_map_count);
	const bool can_trace_sky = passes.deferred_lighting && passes.gbuffer && render_settings_.lighting_model == ELightingModel::kPBR &&
		passes.diffuse_ibl_sky_visibility && !rendering_isolated_actor;
	const bool trace_radeon_sky = can_trace_sky && passes.diffuse_ibl_sky_method == EDiffuseSkyVisibilityMethod::kRadeonRays;
	const bool light_diffuse_ibl = passes.deferred_lighting && passes.gbuffer && render_settings_.lighting_model == ELightingModel::kPBR &&
		(environment.diffuse_irradiance || (can_trace_sky && environment.radiance)) && scene.getDiffuseIblIntensity() > 0.0f;
	const bool show_diffuse_ibl = debug_view == EDebugRenderView::kFinal || debug_view == EDebugRenderView::kLightingHDR ||
		debug_view == EDebugRenderView::kScreenSpaceReflectionColor || debug_view == EDebugRenderView::kDiffuseIblOnly;
	const bool may_use_ssgi = use_indirect && !use_software_gi && !show_software_gi_probes && !show_gi_sky && !show_rsm &&
		passes.screen_space_global_illumination;
	// The scene BVH includes geometry outside the isolated editor preview.
	const scene::Scene* visibility_scene = passes.point_rsm_visibility && !rendering_isolated_actor ? &scene : nullptr;
	bool request_hybrid = passes.ssgi_rsm_hybrid && passes.screen_space_global_illumination && !show_rsm && !reflective_maps.empty();
	if (request_hybrid && !deferred_lighting_pass_->getRsmSourceLighting())
	{
		FrameTargetResize targets(render_device_.getResourceManager());
		const uint32_t width = scene_lighting_hdr_->getWidth();
		const uint32_t height = scene_lighting_hdr_->getHeight();
		deferred_lighting_pass_->allocateRsmSourceLighting(width, height, targets);
		global_illumination_pass_->allocateHybridTargets(width, height, targets);
		request_hybrid = targets.apply();
	}
	const EPointRsmOutput rsm_view = show_rsm_history ? EPointRsmOutput::kHistoryLength : show_rsm_gather ? EPointRsmOutput::kGather :
		(show_indirect || request_hybrid ? EPointRsmOutput::kIndirect : EPointRsmOutput::kComposite);
	ITexture* rsm_target = reflective_maps.empty() ? nullptr :
		point_rsm_pass_->prepare(reflective_maps, visibility_scene, *scene_lighting_hdr_, rsm_view, passes);
	const bool use_hybrid = request_hybrid && rsm_target;
	const bool use_ssgi = may_use_ssgi && (!rsm_target || use_hybrid);
	const bool hybrid_diffuse = use_software_gi && trace_software_gi_pixels && passes.software_gi_ssgi_fallback &&
		passes.software_gi_diffuse_bounces == 1 && passes.software_gi_sky_bounce && !show_gi_sky;
	const bool output_ssgi_source = use_ssgi || hybrid_diffuse;
	const bool ssgi_hierarchy = output_ssgi_source && passes.ssgi_trace_method == ESsgiTraceMethod::kFidelityFxSssr;
	const bool ssr_hierarchy = (composite_ssr || show_reflection_color || render_settings_.debug_view == EDebugRenderView::kScreenSpaceReflectionHits) &&
		passes.ssr_trace_method == ESsgiTraceMethod::kFidelityFxSssr;
	const ITexture* screen_depth_pyramid = nullptr;
	if (ssgi_hierarchy || ssr_hierarchy)
	{
		if (!screen_space_depth_pyramid_initialized_)
		{
			screen_space_depth_pyramid_ = ScreenSpaceDepthPyramid::create(render_device_);
			screen_space_depth_pyramid_initialized_ = true;
		}
		if (screen_space_depth_pyramid_)
		{
			const char* name = ssgi_hierarchy ? (hybrid_diffuse ? "Indirect Diffuse/Depth hierarchy" : "SSGI depth hierarchy")
				: "SSR depth hierarchy";
			screen_depth_pyramid = screen_space_depth_pyramid_->execute(depth_texture, name);
		}
	}
	std::array<uint32_t, kMaxPointRsmLights> rsm_light_indices;
	if (use_hybrid)
	{
		std::transform(reflective_maps.begin(), reflective_maps.end(), rsm_light_indices.begin(), [&point_lights](const PointReflectiveShadowMap& map)
		{
			return static_cast<uint32_t>(map.light - point_lights.data());
		});
	}
	const std::span<const uint32_t> rsm_lights = std::span(rsm_light_indices).first(use_hybrid ? reflective_maps.size() : 0);


	const bool show_ambient_occlusion = debug_view == EDebugRenderView::kAmbientOcclusion;
	const bool use_diffuse_ibl = (show_diffuse_ibl || output_ssgi_source) && light_diffuse_ibl;
	bool show_sky_irradiance = false;
#ifndef BOREAL_DEPLOY
	show_sky_irradiance = getPassResourcePreview() == EPassMapResource::kDiffuseSkyIrradiance;
#endif
	const bool unified_for_gi = trace_radeon_sky && use_software_gi && trace_software_gi_pixels;
	const bool trace_sky_irradiance = can_trace_sky && environment.radiance && (use_diffuse_ibl || show_sky_irradiance || unified_for_gi);
	const bool share_primary_rays = unified_for_gi && trace_sky_irradiance;
	const auto trace_ssr = [&]
	{
		return screen_space_reflections_pass_->execute(camera, { depth_texture, *gbuffer_normal_, *gbuffer_material_,
			ssr_hierarchy ? screen_depth_pyramid : nullptr, gbuffer_geometric_normal_ },
			passes.ssr_max_trace_distance, passes.ssr_noise_pattern, passes.ssr_step_count);
	};
	// SSR traversal reads only the G-buffer, so its hit confidence can be consumed by both independent and paired specular rays.
	const bool hybrid_specular = passes.software_specular_ssr_fallback && trace_software_specular && composite_ssr;
	const bool early_ssr_ready = hybrid_specular && trace_ssr();
	const SoftwareGiReceivers gi_receivers{
		depth_texture, *gbuffer_normal_, *gbuffer_base_color_, *gbuffer_material_, *gbuffer_emissive_, *gbuffer_specular_, *gbuffer_motion_,
		gbuffer_geometric_normal_, &deferred_lighting_pass_->getSpecularResponse(),
		has_shadow && passes.software_gi_sun_csm ? directional_shadow_pass_.get() : nullptr,
		early_ssr_ready ? &screen_space_reflections_pass_->getHitTexture() : nullptr,
		early_ssr_ready ? scene_lighting_hdr_ : nullptr,
		hybrid_diffuse ? &deferred_lighting_pass_->getSsgiSourceLighting() : nullptr,
		ssgi_hierarchy ? screen_depth_pyramid : nullptr,
		early_ssr_ready && ssr_hierarchy && screen_depth_pyramid
	};
	const SoftwareGiSky specular_sky{ environment.radiance, scene.getDiffuseIblIntensity() };
	const bool pair_primary_rays = (passes.pair_gi_specular_primary_rays || passes.pair_gi_specular_bounces || passes.pair_gi_specular_shadows) &&
		use_software_gi &&
		trace_software_gi_pixels && trace_software_specular;
	auto paired = pair_primary_rays
		? software_gi_pass_->preparePairedPrimary(camera, gi_receivers, software_gi_lights,
			software_gi_sky, specular_sky, passes, share_primary_rays)
		: PairedPrimaryRays{};
	const DiffuseSkyResult diffuse_sky = trace_sky_irradiance
		? deferred_lighting_pass_->traceDiffuseSky(camera, depth_texture, *gbuffer_normal_, *gbuffer_geometric_normal_,
			*environment.radiance, opaque.first(mesh_instance_count), ray_geometry_version_, mesh_snapshot_version_,
			*gbuffer_motion_, motion_frame, passes, trace_radeon_sky ? getRadeonRaysScene() : nullptr, share_primary_rays, hybrid_diffuse,
			ssgi_hierarchy ? screen_depth_pyramid : nullptr, paired)
		: DiffuseSkyResult{};
	if (paired && share_primary_rays && diffuse_sky.primary.rays != paired.diffuse.rays)
	{
		paired = !diffuse_sky.primary
			? software_gi_pass_->preparePairedPrimary(camera, gi_receivers, software_gi_lights, software_gi_sky, specular_sky, passes, false)
			: PairedPrimaryRays{};
	}
	const bool use_screen_ao = use_diffuse_ibl && !diffuse_sky.texture;
	const ITexture* ambient_visibility = default_white_texture_;
	if (passes.ambient_occlusion && (show_ambient_occlusion || use_screen_ao))
	{
		ambient_occlusion_pass_->execute(camera, { depth_texture, *gbuffer_normal_, *gbuffer_material_, *gbuffer_motion_ }, passes);
		const bool filtered = render_settings_.ambient_occlusion == EAmbientOcclusion::kXeGtao
			? passes.xegtao_denoise != EXeGtaoDenoise::kOff : passes.ambient_occlusion_blur;
		ambient_visibility = &ambient_occlusion_pass_->getOutput(filtered);
	}
	else
	{
		ambient_occlusion_pass_->invalidateHistory();
	}


	if (passes.deferred_lighting && !show_gi_sky)
	{
		const DeferredLightingInputs lighting_inputs = {
			depth_texture, *gbuffer_base_color_,
			*gbuffer_normal_, *gbuffer_material_, *gbuffer_geometric_normal_, *gbuffer_emissive_, *gbuffer_specular_,
			*ambient_visibility,
			has_shadow ? directional_shadow_pass_->getOutput() : *default_white_texture_,
			*default_white_texture_,
			*default_black_cube_,
			environment.diffuse_irradiance,
			diffuse_sky,
			environment.specular_radiance,
			specular_brdf_lut,
			point_shadows.maps,
			rsm_lights
		};

		deferred_lighting_pass_->execute(
			scene, camera, render_settings_.lighting_model, lighting_inputs,
			*scene_lighting_hdr_, passes, output_reflection_inputs, output_ssgi_source, debug_view);
	}
	else
	{
		ITexture& lighting = *scene_lighting_hdr_;
		ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, "Clear Scene Lighting");
		commands.transitionTexture(lighting, EResourceState::kShaderResource, EResourceState::kRenderTarget);
		commands.clearRenderTarget(lighting, 0.0f, 0.0f, 0.0f, 0.0f);
		commands.transitionTexture(lighting, EResourceState::kRenderTarget, EResourceState::kShaderResource);
		render_device_.submitCommandList(commands);
	}

	const ITexture* rsm_output = nullptr;
	if (rsm_target)
	{
		const PointRsmInputs inputs = {
			depth_texture, *gbuffer_normal_, *gbuffer_geometric_normal_, *gbuffer_base_color_, *gbuffer_material_, *gbuffer_emissive_,
			*gbuffer_specular_, *gbuffer_motion_, previous_view_projection_, mesh_instance_version_
		};
		rsm_output = &point_rsm_pass_->execute(camera, reflective_maps, inputs, *rsm_target, rsm_view, passes);
	}
	else
	{
		point_rsm_pass_->invalidateHistory();
	}
	if (use_ssgi)
	{
		const ITexture* rsm_source_lighting = use_hybrid ? deferred_lighting_pass_->getRsmSourceLighting() : nullptr;
		global_illumination_pass_->execute(camera, {
			depth_texture, *gbuffer_normal_, deferred_lighting_pass_->getSsgiSourceLighting(), *gbuffer_base_color_, *gbuffer_material_,
			*gbuffer_geometric_normal_, *gbuffer_emissive_, *gbuffer_specular_, *gbuffer_motion_,
			rsm_source_lighting, rsm_lights, ssgi_hierarchy ? screen_depth_pyramid : nullptr
		}, previous_view_projection_, passes, render_settings_.lighting_model);
		if (!show_indirect || use_hybrid)
		{
			global_illumination_pass_->composite(*scene_lighting_hdr_, use_hybrid ? rsm_output : nullptr, rsm_source_lighting, show_indirect);
		}
	}
	else
	{
		global_illumination_pass_->invalidateHistory();
		if (show_indirect && !rsm_output)
		{
			global_illumination_pass_->clearOutput(show_ssgi_raw);
		}
	}

	auto diffuse_primary = diffuse_sky.primary ? diffuse_sky.primary : paired.diffuse;
	if (paired && (passes.pair_gi_specular_bounces || passes.pair_gi_specular_shadows))
	{
		software_gi_pass_->preparePairedSecondary(gi_receivers, software_gi_lights, software_gi_sky, specular_sky, passes,
			diffuse_primary, paired.specular);
	}
	const ITexture* software_gi_output = use_software_gi
		? software_gi_pass_->resolve(camera, gi_receivers, show_indirect ? nullptr : scene_lighting_hdr_, show_software_gi_probes,
			trace_software_gi_pixels ? &software_gi_lights : nullptr, software_gi_sky, passes, diffuse_primary)
		: nullptr;
	const bool hybrid_diffuse_active = software_gi_output && trace_software_gi_pixels && software_gi_pass_->usedScreenTrace();
	const bool show_sun_disk = scene.showsSunDisk() && scene.hasDirectionalLight() && sun.enabled &&
		sun.intensity > 0.0f && sun.direction_to_light.lengthSq() > 0.0f;
	const ITexture* sky_radiance = environment.radiance ? environment.radiance : (show_sun_disk ? default_black_texture_ : nullptr);
	if (passes.sky && !isolate_lighting && sky_radiance)
	{
		sky_pass_->execute(camera, depth_texture, *scene_lighting_hdr_, *sky_radiance, show_sun_disk ? &sun : nullptr);
	}
	const ITexture* software_specular = trace_software_specular
		? software_gi_pass_->resolveSpecular(camera, gi_receivers, software_gi_lights, specular_sky, passes, paired.specular)
		: nullptr;
	if (software_gi_pass_ && !software_specular)
	{
		software_gi_pass_->invalidateSpecularHistory();
	}

	const bool show_reflections = show_reflection_color || render_settings_.debug_view == EDebugRenderView::kScreenSpaceReflectionHits;
	const bool trace_reflections = show_reflections || composite_ssr;
	const bool ssr_ready = hybrid_specular ? early_ssr_ready : (trace_reflections && trace_ssr());
	composite_ssr &= ssr_ready;
	const bool composite_reflections = composite_ssr || software_specular || show_reflection_debug;
	const EReflectionCompositeOutput reflection_output = show_reflection_sources ? EReflectionCompositeOutput::kSources :
		(show_software_specular ? EReflectionCompositeOutput::kSoftwareSpecular : EReflectionCompositeOutput::kSceneColor);
	const ITexture& reflection_ibl = output_reflection_inputs ? deferred_lighting_pass_->getSpecularIbl() : *default_black_texture_;
	ITexture& scene_color_hdr = composite_reflections
		? screen_space_reflections_pass_->composite(*scene_lighting_hdr_, reflection_ibl, deferred_lighting_pass_->getSpecularResponse(),
			software_specular, composite_ssr, early_ssr_ready && software_specular, reflection_output)
		: *scene_lighting_hdr_;
#ifndef BOREAL_DEPLOY
	if (viewport_grid_spacing_ > 0.0f && !world_grid_pipeline_unavailable_ && !show_indirect && !show_reflection_debug)
	{
		drawWorldGrid(camera, scene_color_hdr, viewport_grid_spacing_);
	}
#endif
	if (draw_translucency)
	{
		const ForwardTranslucencyInputs inputs = {
			environment.diffuse_irradiance ? *environment.diffuse_irradiance : *default_white_texture_,
			environment.diffuse_irradiance ? scene.getDiffuseIblIntensity() : 0.0f,
			depth_texture, scene_color_hdr,
			has_shadow ? directional_shadow_pass_->getShadowMap() : *default_white_texture_,
			has_shadow ? &directional_shadow_pass_->getSamplingConstants() : nullptr
		};
		forward_translucency_pass_->execute(draws.translucent, camera, scene.getDirectionalLight(), inputs, passes.gpu_sorting ? gpu_meshes : nullptr,
			mesh_snapshot_version_, translucent_version_);
	}

	ITexture& shadow_visibility = has_shadow ? directional_shadow_pass_->getOutput() : *default_white_texture_;
	ITexture& shadow_debug_source = show_shadow_map ? directional_shadow_pass_->getShadowMap() : shadow_visibility;

	const ITexture* indirect_output = software_gi_output ? software_gi_output : ((use_hybrid || show_gi_sky) ? scene_lighting_hdr_ : rsm_output);
	const PostprocessInputs postprocess_inputs = {
		show_indirect ? (indirect_output ? *indirect_output : global_illumination_pass_->getOutput(show_ssgi_raw)) : scene_color_hdr,
		depth_texture,
		*gbuffer_base_color_,
		*gbuffer_normal_,
		*gbuffer_material_,
		*ambient_visibility,
		*gbuffer_motion_,
		shadow_debug_source,
		show_reflections ? screen_space_reflections_pass_->getHitTexture() : *scene_lighting_hdr_,
		jitter_pixels,
		camera.getNearPlane(),
		camera.getFarPlane()
	};
	const EDebugRenderView postprocess_view = show_reflection_sources ? EDebugRenderView::kLightingHDR : output_view;
	postprocess_pass_->execute(postprocess_inputs, output_target, postprocess_view, passes, output, delta_seconds);

#ifndef BOREAL_DEPLOY
	using Resource = EPassMapResource;
	const Resource reflection_color = show_reflection_sources ? Resource::kReflectionSources :
		(show_software_specular ? Resource::kSoftwareSpecularContribution : Resource::kOpaqueColor);
	PostprocessPass::PassMapTextures textures = postprocess_pass_->getPassMapTextures();
	const auto add_texture = [&textures](Resource id, const ITexture* texture)
	{
		textures[static_cast<size_t>(id)] = texture;
	};
	add_texture(Resource::kDepth, &depth_texture);
	add_texture(Resource::kGBufferAlbedo, gbuffer_base_color_);
	add_texture(Resource::kGBufferNormal, gbuffer_normal_);
	add_texture(Resource::kGBufferMaterial, gbuffer_material_);
	add_texture(Resource::kGBufferMotion, gbuffer_motion_);
	add_texture(Resource::kShadowVisibility, has_shadow ? &shadow_visibility : nullptr);
	add_texture(Resource::kPointShadowDepth, point_shadows.maps.front().texture);
	add_texture(Resource::kSsao, ambient_visibility != default_white_texture_ ? ambient_visibility : nullptr);
	const ITexture* sky_irradiance = diffuse_sky.texture;
	add_texture(Resource::kDiffuseSkyIrradiance, sky_irradiance);
	if (!reflective_maps.empty())
	{
		add_texture(Resource::kRsmCaptureDepth, reflective_maps.front().depth);
		add_texture(Resource::kRsmCaptureReflectance, reflective_maps.front().reflectance);
		add_texture(Resource::kRsmCaptureNormal, reflective_maps.front().normal);
	}
	add_texture(Resource::kSsgiSource, output_ssgi_source ? &deferred_lighting_pass_->getSsgiSourceLighting() : nullptr);
	add_texture(Resource::kLightingHdr, scene_lighting_hdr_);
	add_texture(Resource::kRsmIndirect, rsm_output);
	add_texture(Resource::kSsgiIndirect, use_ssgi && !show_ssgi_raw ? &global_illumination_pass_->getOutput(false) : nullptr);
	add_texture(Resource::kSsgiRaw, use_ssgi ? &global_illumination_pass_->getOutput(true) : nullptr);
	add_texture(Resource::kSoftwareGiIndirect, software_gi_output);
	add_texture(Resource::kReflectionHits, ssr_ready ? &screen_space_reflections_pass_->getHitTexture() : nullptr);
	add_texture(Resource::kSoftwareSpecular, software_specular);
	if (output_reflection_inputs)
	{
		add_texture(Resource::kSpecularIbl, &deferred_lighting_pass_->getSpecularIbl());
		add_texture(Resource::kSpecularResponse, &deferred_lighting_pass_->getSpecularResponse());
	}
	add_texture(reflection_color, composite_reflections ? &scene_color_hdr : nullptr);

	for (size_t index = 0; index < textures.size(); ++index)
	{
		PassMapResourceInfo& info = pass_map_resources_[index];
		info = {};
		if (const ITexture* texture = textures[index])
		{
			const ITexture::Desc& desc = texture->getDesc();
			info.format = desc.format;
			info.width = desc.width;
			info.height = desc.height;
			info.layers = desc.cube ? 6 : desc.depth;
		}
	}
	const auto record_buffer = [this](Resource id, const IBuffer* buffer, uint32_t stride, bool indirect_arguments = false)
	{
		if (buffer)
		{
			PassMapResourceInfo& info = pass_map_resources_[static_cast<size_t>(id)];
			info.buffer_bytes = buffer->getDesc().size;
			info.buffer_stride = stride != 0 ? stride : buffer->getDesc().stride;
			info.indirect_arguments = indirect_arguments;
		}
	};
	if (gpu_meshes)
	{
		record_buffer(Resource::kVisibleInstances, &gpu_meshes->visible_indices, 0);
		record_buffer(Resource::kOpaqueDrawIndices, &gpu_meshes->sorted_opaque_indices, 0);
		record_buffer(Resource::kDrawArguments, &gpu_meshes->arguments, GpuMeshCullingOutput::kArgumentBytes, true);
	}
	if (passes.deferred_lighting)
	{
		record_buffer(Resource::kPointLightTiles, deferred_lighting_pass_->getPointLightTileMasks(), sizeof(uint32_t));
	}

	const Resource preview_resource = getPassResourcePreview();
	const size_t preview_index = static_cast<size_t>(preview_resource);
	if (preview_resource != Resource::kNone && preview_index < textures.size())
	{
		if (const ITexture* texture = textures[preview_index])
		{
			using Mode = PostprocessPass::PreviewMode;
			Mode mode = Mode::kHdr;
			math::Vector2 depth_range{ camera.getNearPlane(), camera.getFarPlane() };
			if (isDepthTextureFormat(texture->getDesc().format))
			{
				mode = Mode::kDepth;
				if (preview_resource == Resource::kPointShadowDepth)
				{
					const PointShadowMap& shadow = point_shadows.maps.front();
					depth_range = { shadow.near_plane, shadow.light->radius };
				}
				else if (preview_resource == Resource::kRsmCaptureDepth)
				{
					const PointReflectiveShadowMap& capture = reflective_maps.front();
					depth_range = { capture.near_plane, capture.light->radius };
				}
			}
			else if (preview_resource == Resource::kAutoExposure)
			{
				mode = Mode::kExposure;
			}
			else if (preview_resource == Resource::kToneMappedColor)
			{
				mode = Mode::kLdr;
			}
			else if (preview_resource == Resource::kRsmCaptureNormal)
			{
				mode = Mode::kEncodedNormal;
			}
			ITexture* depth_write_source = texture == &depth_texture ? &depth_texture : nullptr;
			postprocess_pass_->previewResource(*texture, output_target, output, mode, depth_range, depth_write_source);
		}
	}

	using Pass = ERenderPass;
	using State = ERenderPassStatus;
	const bool has_deferred_inputs = passes.gbuffer && passes.deferred_lighting;
	const bool pbr = render_settings_.lighting_model == ELightingModel::kPBR;
	const State deferred_blocker = has_deferred_inputs ? State::kDebugView : State::kNeedsDeferredInputs;

	State mesh_culling_status = State::kScheduled;
	if (!use_gpu_culling)
	{
		mesh_culling_status = gpu_mesh_culling_pass_ ? State::kNoConsumers : State::kGpuFallback;
	}
	else if (mesh_instance_count == 0 && draws.translucent.empty())
	{
		mesh_culling_status = State::kNoInstances;
	}
	else if (!gpu_meshes)
	{
		mesh_culling_status = State::kGpuFallback;
	}
	pass_frame_status_.set(Pass::kGpuMeshCulling, passes.gpu_mesh_culling, mesh_culling_status);

	const bool sorted_opaque = gpu_meshes && &gpu_meshes->sorted_opaque_indices != &gpu_meshes->visible_indices;
	const bool sorted_translucent = draw_translucency && forward_translucency_pass_->scheduledGpuSort();
	const State point_sort = passes.deferred_lighting ? deferred_lighting_pass_->getPointLightSortStatus() : State::kNothingToSort;
	State sorting_status = State::kNothingToSort;
	if (sorted_opaque || sorted_translucent || point_sort == State::kScheduled)
	{
		sorting_status = State::kScheduled;
	}
	else if (point_sort == State::kGpuFallback || (gpu_meshes && gpu_meshes->depth_sort_requested) ||
		(draw_translucency && gpu_meshes) || (use_gpu_culling && mesh_culling_status == State::kGpuFallback))
	{
		sorting_status = State::kGpuFallback;
	}
	else if (!passes.gpu_mesh_culling && (draw_translucency || ((passes.depth_prepass || passes.gbuffer) && mesh_instance_count > 1)))
	{
		sorting_status = State::kNeedsGpuCulling;
	}
	pass_frame_status_.set(Pass::kGpuSorting, passes.gpu_sorting, sorting_status);

	pass_frame_status_.set(Pass::kDepthPrepass, passes.depth_prepass);
	pass_frame_status_.set(Pass::kGBuffer, passes.gbuffer);
	const State directional_shadow_status = has_shadow ? State::kScheduled :
		(debug_view == EDebugRenderView::kShadowMap ? State::kDebugOutput : State::kNoActiveLight);
	pass_frame_status_.set(Pass::kDirectionalShadows, passes.directional_shadows, directional_shadow_status);
	const State point_shadow_status = use_point_shadows ? point_shadows.status :
		(!has_deferred_inputs || debug_view == EDebugRenderView::kDiffuseIblOnly ? deferred_blocker : State::kShadowStrengthZero);
	pass_frame_status_.set(Pass::kPointShadows, passes.point_shadows, point_shadow_status);

	const State ao_status = show_ambient_occlusion || use_screen_ao ? State::kScheduled : State::kNoConsumers;
	pass_frame_status_.set(Pass::kSsao, passes.ambient_occlusion, ao_status);
	pass_frame_status_.ao_method = render_settings_.ambient_occlusion;
	pass_frame_status_.ao_nrd_active = ambient_occlusion_pass_->usedNrd();
	const State light_culling_status = passes.deferred_lighting ? deferred_lighting_pass_->getPointLightCullingStatus()
		: State::kNeedsDeferredLighting;
	pass_frame_status_.set(Pass::kPointLightCulling, passes.tiled_point_lights, light_culling_status);
	pass_frame_status_.set(Pass::kDeferredLighting, passes.deferred_lighting);

	const State ssgi_blocker = use_software_gi ? State::kUsingSoftwareGi : deferred_blocker;
	const State ssgi_status = use_ssgi ? State::kScheduled : (rsm_output && !show_rsm ? State::kUsingPointRsm : ssgi_blocker);
	pass_frame_status_.set(Pass::kSsgi, passes.global_illumination && passes.screen_space_global_illumination, ssgi_status);
	State rsm_status = deferred_blocker;
	if (rsm_output)
	{
		rsm_status = State::kScheduled;
	}
	else if (use_software_gi)
	{
		rsm_status = State::kUsingSoftwareGi;
	}
	else if (use_indirect && !show_ssgi_raw)
	{
		if (!pbr)
		{
			rsm_status = State::kNeedsPbr;
		}
		else if (!passes.point_shadows)
		{
			rsm_status = State::kNeedsPointShadows;
		}
		else
		{
			rsm_status = reflective_maps.empty() ? State::kNoCaptures : State::kPreparationFailed;
		}
	}
	pass_frame_status_.set(Pass::kPointRsm, passes.global_illumination && passes.point_light_rsm, rsm_status);
	State software_status = deferred_blocker;
	if (software_gi_output)
	{
		software_status = show_software_gi_probes ? State::kDebugOutput : State::kScheduled;
	}
	else if (use_indirect && !show_ssgi_raw && !show_rsm && !rendering_isolated_actor)
	{
		software_status = pbr ? State::kPreparationFailed : State::kNeedsPbr;
	}
	pass_frame_status_.set(Pass::kSoftwareGi, passes.global_illumination && (passes.software_gi || show_software_gi_probes || show_gi_sky), software_status);
	using GiMethod = EGlobalIlluminationMethod;
	GiMethod& gi_method = pass_frame_status_.gi_method;
	gi_method = GiMethod::kNone;
	if (software_gi_output)
	{
		gi_method = hybrid_diffuse_active ? GiMethod::kSsgiWithSoftwareGi :
			(trace_software_gi_pixels ? GiMethod::kSoftwarePixels : GiMethod::kSoftwareProbes);
	}
	else if (use_ssgi)
	{
		gi_method = use_hybrid ? GiMethod::kSsgiWithRsm : GiMethod::kSsgi;
	}
	else if (rsm_output)
	{
		gi_method = GiMethod::kRsm;
	}
	const State gi_blocker = passes.software_gi ? software_status : (passes.point_light_rsm ? rsm_status : ssgi_status);
	const bool any_gi_enabled = passes.software_gi || passes.screen_space_global_illumination || passes.point_light_rsm || show_software_gi_probes;
	pass_frame_status_.set(Pass::kGlobalIllumination, passes.global_illumination && any_gi_enabled,
		gi_method != GiMethod::kNone ? State::kScheduled : gi_blocker);

	const State sky_status = isolate_lighting ? State::kDebugView : (sky_radiance ? State::kScheduled : State::kNoEnvironment);
	pass_frame_status_.set(Pass::kSky, passes.sky, sky_status);
	State reflection_blocker = deferred_blocker;
	if (has_deferred_inputs && debug_view == EDebugRenderView::kFinal)
	{
		reflection_blocker = pbr ? State::kNeedsSpecularBrdf : State::kNeedsPbr;
	}
	const State ssr_status = ssr_ready ? (show_reflections ? State::kDebugOutput : State::kScheduled) :
		(trace_reflections ? State::kPreparationFailed : reflection_blocker);
	pass_frame_status_.set(Pass::kSsr, passes.screen_space_reflections || show_reflections, ssr_status);

	State software_specular_status = reflection_blocker;
	if (software_specular)
	{
		software_specular_status = State::kScheduled;
	}
	else if (use_software_specular)
	{
		software_specular_status = State::kPreparationFailed;
	}
	else if (can_composite_reflections)
	{
		software_specular_status = rendering_isolated_actor ? State::kDebugView : State::kNoEnvironment;
	}
	pass_frame_status_.set(Pass::kSoftwareSpecular, passes.software_specular_reflections, software_specular_status);
	const State composite_status = show_reflection_debug ? State::kDebugOutput :
		(composite_reflections ? State::kScheduled : State::kNoReflectionInputs);
	pass_frame_status_.set(Pass::kReflectionComposite, composite_status);

	const bool debug_composite_bypass = show_reflection_color || show_reflection_debug || isolate_lighting;
	const State translucency_status = debug_composite_bypass ? State::kDebugView :
		(draw_translucency ? State::kScheduled : State::kNoTranslucency);
	pass_frame_status_.set(Pass::kForwardTranslucency, passes.forward_translucency, translucency_status);

	const RenderPassFrameStatus& postprocess_status = postprocess_pass_->getFrameStatus();
	for (size_t index = static_cast<size_t>(Pass::kPostprocess); index < kRenderPassCount; ++index)
	{
		pass_frame_status_.statuses[index] = postprocess_status.statuses[index];
	}

	PassMapFrameGraph& graph = pass_map_graph_;
	graph.reset();
	if (gpu_meshes && (passes.depth_prepass || passes.gbuffer))
	{
		graph.write(Pass::kGpuMeshCulling, { Resource::kVisibleInstances, Resource::kDrawArguments });
		if (sorted_opaque)
		{
			graph.read(Pass::kGpuSorting, { Resource::kVisibleInstances, Resource::kDrawArguments });
		}
		graph.write(sorted_opaque ? Pass::kGpuSorting : Pass::kGpuMeshCulling, { Resource::kOpaqueDrawIndices });
	}
	if (passes.depth_prepass)
	{
		if (gpu_meshes)
		{
			graph.read(Pass::kDepthPrepass, { Resource::kOpaqueDrawIndices, Resource::kDrawArguments });
		}
		graph.write(Pass::kDepthPrepass, { Resource::kDepth });
	}
	if (passes.gbuffer)
	{
		if (gpu_meshes)
		{
			graph.read(Pass::kGBuffer, { Resource::kOpaqueDrawIndices, Resource::kDrawArguments });
		}
		if (passes.depth_prepass)
		{
			graph.read(Pass::kGBuffer, { Resource::kDepth });
		}
		else
		{
			graph.write(Pass::kGBuffer, { Resource::kDepth });
		}
		graph.write(Pass::kGBuffer, { Resource::kGBufferAlbedo, Resource::kGBufferNormal, Resource::kGBufferMaterial, Resource::kGBufferMotion });
	}
	if (has_shadow)
	{
		graph.read(Pass::kDirectionalShadows, { Resource::kDepth, Resource::kGBufferNormal });
		graph.write(Pass::kDirectionalShadows, { Resource::kShadowVisibility });
	}
	if (point_shadows.maps.front().texture && passes.point_shadow_strength_percent > 0)
	{
		graph.write(Pass::kPointShadows, { Resource::kPointShadowDepth });
	}
	if (!reflective_maps.empty())
	{
		graph.write(Pass::kPointShadows, { Resource::kRsmCaptureDepth, Resource::kRsmCaptureReflectance, Resource::kRsmCaptureNormal });
	}
	if (ambient_visibility != default_white_texture_)
	{
		graph.read(Pass::kSsao, { Resource::kDepth, Resource::kGBufferNormal });
		if (ambient_occlusion_pass_->usedNrd())
		{
			graph.read(Pass::kSsao, { Resource::kGBufferMotion });
		}
		graph.write(Pass::kSsao, { Resource::kSsao });
	}
	if (passes.deferred_lighting)
	{
		if (deferred_lighting_pass_->getPointLightTileMasks())
		{
			graph.write(Pass::kPointLightCulling, { Resource::kPointLightTiles });
			graph.read(Pass::kDeferredLighting, { Resource::kPointLightTiles });
		}
		graph.read(Pass::kDeferredLighting, { Resource::kDepth, Resource::kGBufferAlbedo, Resource::kGBufferNormal, Resource::kGBufferMaterial });
		if (has_shadow)
		{
			graph.read(Pass::kDeferredLighting, { Resource::kShadowVisibility });
		}
		if (point_shadows.maps.front().texture && passes.point_shadow_strength_percent > 0)
		{
			graph.read(Pass::kDeferredLighting, { Resource::kPointShadowDepth });
		}
		if (use_screen_ao && ambient_visibility != default_white_texture_)
		{
			graph.read(Pass::kDeferredLighting, { Resource::kSsao });
		}
		if (sky_irradiance)
		{
			graph.write(Pass::kDeferredLighting, { Resource::kDiffuseSkyIrradiance });
			if (use_diffuse_ibl)
			{
				graph.read(Pass::kDeferredLighting, { Resource::kDiffuseSkyIrradiance });
			}
		}
		graph.write(Pass::kDeferredLighting, { Resource::kLightingHdr });
		if (output_reflection_inputs)
		{
			graph.write(Pass::kDeferredLighting, { Resource::kSpecularIbl, Resource::kSpecularResponse });
		}
		if (output_ssgi_source)
		{
			graph.write(Pass::kDeferredLighting, { Resource::kSsgiSource });
		}
	}

	Resource scene_color = Resource::kLightingHdr;
	if (rsm_output)
	{
		graph.read(Pass::kPointRsm, { Resource::kRsmCaptureDepth, Resource::kRsmCaptureReflectance, Resource::kRsmCaptureNormal,
			Resource::kDepth, Resource::kGBufferAlbedo, Resource::kGBufferNormal, Resource::kGBufferMaterial });
		if (!passes.point_rsm_full_resolution)
		{
			graph.read(Pass::kPointRsm, { Resource::kGBufferMotion });
		}
		if (rsm_output == scene_lighting_hdr_)
		{
			graph.read(Pass::kPointRsm, { scene_color });
			graph.write(Pass::kPointRsm, { scene_color });
		}
		else
		{
			graph.write(Pass::kPointRsm, { Resource::kRsmIndirect });
		}
	}
	if (use_ssgi)
	{
		graph.read(Pass::kSsgi, { Resource::kSsgiSource, Resource::kDepth, Resource::kGBufferAlbedo, Resource::kGBufferNormal,
			Resource::kGBufferMaterial });
		if (passes.ssgi_temporal)
		{
			graph.read(Pass::kSsgi, { Resource::kGBufferMotion });
		}
		graph.write(Pass::kSsgi, { Resource::kSsgiRaw, Resource::kSsgiIndirect });
		if (use_hybrid)
		{
			graph.read(Pass::kSsgi, { Resource::kRsmIndirect });
		}
		if (!show_indirect)
		{
			graph.read(Pass::kSsgi, { scene_color });
		}
		if (!show_indirect || use_hybrid)
		{
			graph.write(Pass::kSsgi, { scene_color });
		}
	}
	if (software_gi_output)
	{
		graph.read(Pass::kSoftwareGi, { Resource::kDepth, Resource::kGBufferAlbedo, Resource::kGBufferNormal, Resource::kGBufferMaterial });
		if (hybrid_diffuse_active)
		{
			graph.read(Pass::kSoftwareGi, { Resource::kSsgiSource });
		}
		graph.write(Pass::kSoftwareGi, { Resource::kSoftwareGiIndirect });
		if (!show_indirect)
		{
			graph.read(Pass::kSoftwareGi, { scene_color });
			graph.write(Pass::kSoftwareGi, { scene_color });
		}
	}
	if (passes.sky && !isolate_lighting && sky_radiance)
	{
		graph.read(Pass::kSky, { scene_color, Resource::kDepth });
		graph.write(Pass::kSky, { scene_color });
	}
	if (ssr_ready)
	{
		graph.read(Pass::kSsr, { Resource::kDepth, Resource::kGBufferNormal, Resource::kGBufferMaterial });
		graph.write(Pass::kSsr, { Resource::kReflectionHits });
	}
	if (software_specular)
	{
		graph.read(Pass::kSoftwareSpecular, { Resource::kDepth, Resource::kGBufferAlbedo,
			Resource::kGBufferNormal, Resource::kGBufferMaterial, Resource::kGBufferMotion, Resource::kSpecularResponse });
		if (early_ssr_ready)
		{
			graph.read(Pass::kSoftwareSpecular, { Resource::kReflectionHits, scene_color });
		}
		graph.write(Pass::kSoftwareSpecular, { Resource::kSoftwareSpecular });
	}
	if (composite_reflections)
	{
		if (!show_reflection_debug)
		{
			graph.read(Pass::kReflectionComposite, { scene_color });
		}
		if (output_reflection_inputs && !show_software_specular)
		{
			graph.read(Pass::kReflectionComposite, { Resource::kSpecularIbl });
		}
		if (composite_ssr)
		{
			graph.read(Pass::kReflectionComposite, { Resource::kReflectionHits });
			if (!show_reflection_debug)
			{
				graph.read(Pass::kReflectionComposite, { Resource::kSpecularResponse });
			}
		}
		if (software_specular)
		{
			graph.read(Pass::kReflectionComposite, { Resource::kSoftwareSpecular });
		}
		scene_color = reflection_color;
		graph.write(Pass::kReflectionComposite, { scene_color });
	}
	if (draw_translucency)
	{
		graph.read(Pass::kForwardTranslucency, { scene_color, Resource::kDepth });
		graph.write(Pass::kForwardTranslucency, { scene_color });
	}
	if (show_indirect && software_gi_output)
	{
		scene_color = Resource::kSoftwareGiIndirect;
	}
	else if (show_indirect && !use_hybrid)
	{
		scene_color = rsm_output ? Resource::kRsmIndirect : (show_ssgi_raw ? Resource::kSsgiRaw : Resource::kSsgiIndirect);
	}
	else if (show_reflection_color)
	{
		graph.read(Pass::kPostprocess, { Resource::kReflectionHits });
	}
	postprocess_pass_->recordPassMapConnections(graph, scene_color, output_view);
#endif

#ifndef BOREAL_DEPLOY
	if (radeon_rays_scene_)
	{
		radeon_rays_scene_->tracer().finishStats();
	}
#endif
	const FenceValue frame_fence = render_device_.executeCommandLists(ECommandListType::kDirect);
	if (screen_space_depth_pyramid_)
	{
		screen_space_depth_pyramid_->recordSubmission(frame_fence);
	}
	if (occlusion_depth_pyramid_)
	{
		occlusion_depth_pyramid_->recordSubmission(frame_fence);
	}
	ambient_occlusion_pass_->recordSubmission(frame_fence);
	if (radeon_rays_scene_)
	{
		radeon_rays_scene_->recordSubmission(frame_fence);
	}
	if (software_gi_pass_)
	{
		software_gi_pass_->recordSubmission(frame_fence);
	}
	shadow_draw_batch_.recordSubmission(frame_fence);
	directional_shadow_pass_->recordSubmission(frame_fence);
	if (gpu_mesh_culling_pass_)
	{
		gpu_mesh_culling_pass_->recordSubmission(frame_fence);
	}
	if (point_shadows.maps.front().texture && frame_fence != 0)
	{
		point_shadow_pass_->recordSubmission(frame_fence);
	}
	if (rsm_output && frame_fence != 0)
	{
		point_rsm_pass_->recordSubmission(frame_fence);
	}
	if (!terrain_draws.meshes.empty() && frame_fence != 0)
	{
		terrain_last_use_ = frame_fence;
	}
	if (foliage_instances.count != 0 && frame_fence != 0)
	{
		foliage_last_use_ = frame_fence;
	}
	if (draw_translucency)
	{
		forward_translucency_pass_->recordSubmission(frame_fence);
	}
	if (passes.deferred_lighting)
	{
		deferred_lighting_pass_->recordSubmission(frame_fence);
	}
	// Terrain and foliage draws belong to the frame, appended after the cached scene meshes.
	while (draws.opaque.size() > mesh_instance_count)
	{
		draws.opaque.pop_back();
	}
	previous_view_projection_ = view_projection;
	if (passes.gbuffer)
	{
		rendered_terrain_last_frame_ = render_terrain_in_gbuffer;
		rendered_foliage_last_frame_ = render_foliage_in_gbuffer;
		mesh_history_valid_ = true;
	}
	else
	{
		invalidateMotionHistory();
	}
}


FenceValue DeferredRenderer::prepareSceneResources(const scene::Scene& scene)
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
	const FenceValue fence = render_mesh_cache_->prepareModels(scene.getResourceManager());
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


bool DeferredRenderer::hasModelResources(const std::string& path) const
{
	return render_mesh_cache_->hasFile(path);
}


void DeferredRenderer::setAmbientOcclusion(EAmbientOcclusion implementation)
{
	if (render_settings_.ambient_occlusion == implementation)
	{
		return;
	}

	std::unique_ptr<IAmbientOcclusionPass> replacement = IAmbientOcclusionPass::create(render_device_, pipeline_state_manager_, implementation);
	ASSERT_MSG_RETURN_VOID(replacement, "Failed to create the requested ambient occlusion pass");

	GpuResourceManager& resources = render_device_.getResourceManager();
	FrameTargetResize targets(resources);
	replacement->resize(render_settings_.render_width, render_settings_.render_height, targets);
	ASSERT_MSG_RETURN_VOID(targets.apply(), "Failed to allocate the requested ambient occlusion target");

	render_device_.waitGpuIdle();
	ambient_occlusion_pass_->releaseTargets();
	ambient_occlusion_pass_ = std::move(replacement);
	render_settings_.ambient_occlusion = implementation;
}


void DeferredRenderer::setTaaImplementation(ETaaImplementation implementation)
{
	if (implementation != render_settings_.taa_implementation)
	{
		if (postprocess_pass_->setTaaImplementation(pipeline_state_manager_, implementation, render_settings_.render_width, render_settings_.render_height))
		{
			render_settings_.taa_implementation = implementation;
			invalidateMotionHistory();
		}
	}
}


void DeferredRenderer::invalidateMotionHistory()
{
	rendered_terrain_last_frame_ = false;
	rendered_foliage_last_frame_ = false;
	mesh_history_valid_ = false;
	postprocess_pass_->invalidateTaaHistory();
	ambient_occlusion_pass_->invalidateHistory();
	global_illumination_pass_->invalidateHistory();
	point_rsm_pass_->invalidateHistory();
	if (software_gi_pass_)
	{
		software_gi_pass_->invalidateSpecularHistory();
	}
}


void DeferredRenderer::invalidateExposureHistory()
{
	postprocess_pass_->invalidateExposureHistory();
}


void DeferredRenderer::resize(uint32_t width, uint32_t height)
{
	ASSERT_MSG_RETURN_VOID(width > 0 && height > 0, "Renderer resize requires a nonzero output size");

	if (render_settings_.render_width == width && render_settings_.render_height == height)
	{
		return;
	}

	FrameTargetResize targets(render_device_.getResourceManager());
	allocateResizableTextures(width, height, targets);
	if (!targets.apply())
	{
		LOG_WARNING("DeferredRenderer", "Resize to {}x{} skipped: failed to allocate the replacement frame targets.", width, height);
		return;
	}
	render_settings_.render_width = width;
	render_settings_.render_height = height;
	invalidateMotionHistory();
}


#ifndef BOREAL_DEPLOY
std::span<const DirectionalShadowVolume> DeferredRenderer::getDirectionalShadowVolumes() const
{
	return render_settings_.passes.directional_shadows ? directional_shadow_pass_->getVolumes() : std::span<const DirectionalShadowVolume>{};
}


std::optional<GpuMeshCullingStats> DeferredRenderer::getGpuMeshCullingStats() const
{
	return gpu_mesh_culling_pass_ ? gpu_mesh_culling_pass_->getStats() : std::nullopt;
}


std::optional<PointLightCullingStats> DeferredRenderer::getPointLightCullingStats() const
{
	return render_settings_.passes.deferred_lighting && render_settings_.passes.tiled_point_lights
		? deferred_lighting_pass_->getPointLightCullingStats() : std::nullopt;
}

std::optional<RayTraceStats> DeferredRenderer::getRayTraceStats() const
{
	return radeon_rays_scene_ ? radeon_rays_scene_->tracer().getStats() : std::nullopt;
}


std::optional<BvhStats> DeferredRenderer::getBvhStats() const
{
	return radeon_rays_scene_ ? radeon_rays_scene_->getBvhStats() : std::nullopt;
}


ViewportPick DeferredRenderer::renderViewport(const scene::Scene& scene, const scene::Camera& camera, ITexture& output_target,
	const ViewportRenderSettings& settings, float delta_seconds)
{
	const uint32_t isolated_node = settings.isolated_actor ? settings.isolated_node : UINT32_MAX;
	placement_preview_ = settings.debug_view == EDebugRenderView::kFinal && !settings.isolated_actor ? settings.placement_preview : nullptr;
	const bool has_placement_preview = placement_preview_ != nullptr;
	if (settings.isolated_actor != isolated_actor_.lock() || isolated_node != isolated_node_ ||
		settings.debug_view != previous_viewport_debug_view_ || has_placement_preview != previous_viewport_had_placement_preview_)
	{
		invalidateMotionHistory();
	}
	isolated_actor_ = settings.isolated_actor;
	isolated_node_ = isolated_node;
	previous_viewport_debug_view_ = settings.debug_view;
	previous_viewport_had_placement_preview_ = has_placement_preview;

	const EDebugRenderView saved_view = render_settings_.debug_view;
	render_settings_.debug_view = settings.debug_view;
	pick_x_ = settings.pick_x;
	pick_y_ = settings.pick_y;
	pick_result_ = {};
	const bool show_world_grid = settings.show_world_grid && settings.debug_view == EDebugRenderView::kFinal;
	const float spacing = std::isfinite(settings.world_grid_spacing) && settings.world_grid_spacing > 0.0f ? settings.world_grid_spacing : 1.0f;
	viewport_grid_spacing_ = show_world_grid ? spacing : 0.0f;
	if (viewport_grid_spacing_ != previous_viewport_grid_spacing_)
	{
		postprocess_pass_->invalidateTaaHistory();
		previous_viewport_grid_spacing_ = viewport_grid_spacing_;
	}
	render(scene, camera, output_target, ERenderOutput::kTexture, delta_seconds);
	placement_preview_.reset();
	viewport_grid_spacing_ = 0.0f;
	pick_x_ = UINT32_MAX;
	pick_y_ = UINT32_MAX;
	render_settings_.debug_view = saved_view;
	return std::move(pick_result_);
}
#endif


RadeonRaysScene* DeferredRenderer::getRadeonRaysScene()
{
	if (!radeon_rays_scene_initialized_)
	{
		radeon_rays_scene_ = RadeonRaysScene::create(render_device_);
		radeon_rays_scene_initialized_ = true;
		if (radeon_rays_scene_)
		{
			radeon_rays_scene_->tracer().setCompactionMode(render_settings_.passes.ray_compaction, render_settings_.passes.reuse_shadow_visibility);
			radeon_rays_scene_->tracer().setSortingMode(render_settings_.passes.ray_sorting);
			radeon_rays_scene_->tracer().setPruneWidePending(render_settings_.passes.ray_tracing_prune_pending);
			radeon_rays_scene_->setBvhMode(render_settings_.passes.ray_tracing_bvh_mode,
				render_settings_.passes.ray_tracing_cluster_triangles, render_settings_.passes.ray_tracing_leaf_triangles);
		}
#ifndef BOREAL_DEPLOY
		if (radeon_rays_scene_)
		{
			radeon_rays_scene_->tracer().beginStats(ray_trace_stats_enabled_, ray_trace_frame_, bvh_traversal_stats_enabled_);
		}
#endif
	}
	return radeon_rays_scene_.get();
}


DeferredRenderer::~DeferredRenderer()
{}


DeferredRenderer::DeferredRenderer(IRenderDevice& render_device, const RenderSettings& render_settings)
	: IRenderer(render_device, render_settings)
	, shadow_draw_batch_(render_device)
{}


bool DeferredRenderer::initTextures()
{
	FrameTargetResize targets(render_device_.getResourceManager());
	ITexture::Desc desc = {};
	desc.width = 1;
	desc.height = 1;
	desc.format = ETextureFormat::kRGBA8_Unorm;
	targets.allocate(default_white_texture_, desc, "DefaultWhiteTexture");
	targets.allocate(default_black_texture_, desc, "DefaultBlackTexture");
	desc.cube = true;
	targets.allocate(default_black_cube_, desc, "DefaultBlackCube");
	allocateResizableTextures(render_settings_.render_width, render_settings_.render_height, targets);

	if (!targets.apply())
	{
		return false;
	}

	static constexpr uint8_t kWhitePixel[4] = { 255, 255, 255, 255 };
	static constexpr uint8_t kBlackFaces[6 * 4] = {};
	default_white_texture_->uploadPixels(kWhitePixel, sizeof(kWhitePixel));
	default_black_texture_->uploadPixels(kBlackFaces, sizeof(kWhitePixel));
	default_black_cube_->uploadPixels(kBlackFaces, sizeof(kBlackFaces));
	invalidateMotionHistory();
	return true;
}


void DeferredRenderer::allocateResizableTextures(uint32_t width, uint32_t height, FrameTargetResize& targets)
{
	ITexture::Desc desc = {};
	desc.width = width;
	desc.height = height;
	desc.format = kSceneDepthFormat;
	targets.allocate(depth_texture_, desc, "DepthPrepassDepth");

	desc.render_target = true;
	desc.format = kGBufferBaseColorFormat;
	targets.allocate(gbuffer_base_color_, desc, "GBufferAlbedo");
	desc.format = kGBufferNormalFormat;
	targets.allocate(gbuffer_normal_, desc, "GBufferWorldNormal");
	desc.format = kGBufferMaterialFormat;
	targets.allocate(gbuffer_material_, desc, "GBufferMaterial");
	desc.format = kGBufferMotionFormat;
	targets.allocate(gbuffer_motion_, desc, "GBufferMotion");
	desc.format = kGBufferGeometricNormalFormat;
	targets.allocate(gbuffer_geometric_normal_, desc, "GBufferGeometricNormal");
	desc.format = kGBufferEmissiveFormat;
	targets.allocate(gbuffer_emissive_, desc, "GBufferEmissive");
	desc.format = kGBufferSpecularFormat;
	targets.allocate(gbuffer_specular_, desc, "GBufferSpecular");
	desc.format = kSceneLightingFormat;
	targets.allocate(scene_lighting_hdr_, desc, "SceneLightingHDR");

	directional_shadow_pass_->resize(width, height, targets);
	ambient_occlusion_pass_->resize(width, height, targets);
	deferred_lighting_pass_->resize(width, height, targets);
	global_illumination_pass_->resize(width, height, targets);
	point_rsm_pass_->resize(width, height, targets);
	screen_space_reflections_pass_->resize(width, height, targets);
	postprocess_pass_->resize(width, height, targets);
}


bool DeferredRenderer::initPipelineStates()
{
	GraphicsPipelineDesc depth_desc = {};
	depth_desc.shader_state.shader_name = "depth_prepass";
	depth_desc.shader_state.shader_stages = EGraphicsShaderStage::kVertex;
	depth_desc.input_layout_state.addAttribute(ESemanticType::kPosition, ETextureFormat::kRGB32_Float);
	depth_desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, 32, 0);
	depth_desc.output_merger_state.depth_stencil.format = kSceneDepthFormat;
	if (!createStaticMeshPipelines(pipeline_state_manager_, depth_desc, depth_prepass_pipelines_) ||
		!createMaskedDepthPipelines(pipeline_state_manager_, depth_desc, masked_depth_prepass_pipelines_) ||
		!createMaskedDepthPipelines(pipeline_state_manager_, depth_desc, foliage_depth_prepass_pipelines_, true))
	{
		return false;
	}
#ifndef BOREAL_DEPLOY
	GraphicsPipelineDesc picking_desc = depth_desc;
	picking_desc.shader_state.addDefine(L"OBJECT_PICKING", L"1");
	picking_desc.output_merger_state.addRenderTarget(ETextureFormat::kR32_Float);
	picking_desc.output_merger_state.depth_stencil.depth_write = false;
	picking_desc.output_merger_state.depth_stencil.depth_func = EDepthFunc::kEqual;
	picking_desc.resource_layout_state[3] = RootParameter::makeConstants32Bits(2, 1, 0);
	if (!createMaskedDepthPipelines(pipeline_state_manager_, picking_desc, picking_pipelines_))
	{
		return false;
	}
#endif

	GraphicsPipelineDesc gbuffer_desc = depth_desc;
	gbuffer_desc.shader_state.shader_name = "gbuffer";
	configureStaticMeshMaterialPipeline(gbuffer_desc);
	gbuffer_desc.output_merger_state.addRenderTarget(kGBufferBaseColorFormat);
	gbuffer_desc.output_merger_state.addRenderTarget(kGBufferNormalFormat);
	gbuffer_desc.output_merger_state.addRenderTarget(kGBufferMaterialFormat);
	gbuffer_desc.output_merger_state.addRenderTarget(kGBufferMotionFormat);
	gbuffer_desc.output_merger_state.addRenderTarget(kGBufferGeometricNormalFormat);
	gbuffer_desc.output_merger_state.addRenderTarget(kGBufferEmissiveFormat);
	gbuffer_desc.output_merger_state.addRenderTarget(kGBufferSpecularFormat);
	gbuffer_desc.output_merger_state.depth_stencil.depth_write = false;
	gbuffer_desc.output_merger_state.depth_stencil.depth_func = EDepthFunc::kEqual;
	if (!createStaticMeshPipelines(pipeline_state_manager_, gbuffer_desc, gbuffer_pipelines_))
	{
		return false;
	}
	gbuffer_desc.output_merger_state.depth_stencil.depth_write = true;
	gbuffer_desc.output_merger_state.depth_stencil.depth_func = EDepthFunc::kLess;
	if (!createStaticMeshPipelines(pipeline_state_manager_, gbuffer_desc, gbuffer_depth_write_pipelines_))
	{
		return false;
	}
	if (render_device_.getInfo().supports_wave_operations &&
		createGpuMeshInstancePipelines(pipeline_state_manager_, depth_desc, gbuffer_desc, gpu_mesh_pipelines_,
			render_device_.getInfo().supports_unbounded_srv_tables))
	{
		gpu_mesh_culling_pass_ = GpuMeshCullingPass::create(render_device_, pipeline_state_manager_);
	}
	GraphicsPipelineDesc foliage_gbuffer_desc = gbuffer_desc;
	foliage_gbuffer_desc.shader_state.addDefine(L"BOREAL_FOLIAGE", L"1");
	foliage_gbuffer_desc.resource_layout_state[1] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, kMeshMaterialTextureCount + 1 } });
	if (!createStaticMeshPipelines(pipeline_state_manager_, foliage_gbuffer_desc, foliage_gbuffer_depth_write_pipelines_))
	{
		return false;
	}
	foliage_gbuffer_desc.output_merger_state.depth_stencil.depth_write = false;
	foliage_gbuffer_desc.output_merger_state.depth_stencil.depth_func = EDepthFunc::kEqual;
	if (!createStaticMeshPipelines(pipeline_state_manager_, foliage_gbuffer_desc, foliage_gbuffer_pipelines_))
	{
		return false;
	}
	gbuffer_desc.shader_state.shader_name = "gbuffer_terrain";
	gbuffer_desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, sizeof(math::Matrix4x4) / sizeof(uint32_t), 0);
	gbuffer_desc.resource_layout_state[1] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 2 * kMeshMaterialTextureCount } });
	gbuffer_desc.resource_layout_state[4] = RootParameter::makeConstants32Bits(3, sizeof(TerrainCoverConstants) / sizeof(uint32_t), 0);
	if (!createStaticMeshPipelines(pipeline_state_manager_, gbuffer_desc, terrain_gbuffer_depth_write_pipelines_))
	{
		return false;
	}
	gbuffer_desc.output_merger_state.depth_stencil.depth_write = false;
	gbuffer_desc.output_merger_state.depth_stencil.depth_func = EDepthFunc::kEqual;
	return createStaticMeshPipelines(pipeline_state_manager_, gbuffer_desc, terrain_gbuffer_pipelines_);
}


void DeferredRenderer::depthPrepass(std::span<const StaticMeshDraw> draws, const math::Matrix4x4& view_projection,
	const GpuMeshCullingOutput* gpu_meshes, const MeshLodView& lod_view)
{
	PROFILE_CPU("Depth prepass");
	ITexture& depth_texture = *depth_texture_;
	ICommandList& command_list = render_device_.acquireCommandList(ECommandListType::kDirect, "Depth prepass");
	command_list.setDepthStencil(depth_texture);
	command_list.clearDepthStencil(depth_texture);
	command_list.setFullscreenViewport(depth_texture);
	if (gpu_meshes)
	{
		drawGpuMeshInstances(command_list, *gpu_meshes, view_projection, gpu_mesh_pipelines_.depth, &gpu_mesh_pipelines_.masked_depth);
	}
	drawStaticMeshDepth(command_list, draws, view_projection, depth_prepass_pipelines_, masked_depth_prepass_pipelines_,
		foliage_depth_prepass_pipelines_, 0, &lod_view);

	render_device_.submitCommandList(command_list);
}


void DeferredRenderer::gBufferPass(std::span<const StaticMeshDraw> meshes, std::span<const StaticMeshDraw> terrain,
	const TerrainMeshes& layers, const math::Matrix4x4& view_projection, const GpuMeshCullingOutput* gpu_meshes,
	const MeshMotionFrame& motion_frame, const MeshLodView& lod_view)
{
	const RenderPassSettings& passes = render_settings_.passes;
	const char* name = passes.gbuffer ? "G-buffer" : "Clear G-buffer";
	PROFILE_CPU(name);
	ITexture& depth_texture = *depth_texture_;
	ICommandList& command_list = render_device_.acquireCommandList(ECommandListType::kDirect, name);
	command_list.transitionTexture(*gbuffer_base_color_, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	command_list.transitionTexture(*gbuffer_normal_, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	command_list.transitionTexture(*gbuffer_material_, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	command_list.transitionTexture(*gbuffer_motion_, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	command_list.transitionTexture(*gbuffer_geometric_normal_, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	command_list.transitionTexture(*gbuffer_emissive_, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	command_list.transitionTexture(*gbuffer_specular_, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	command_list.setRenderTargets(
		{ gbuffer_base_color_, gbuffer_normal_, gbuffer_material_, gbuffer_motion_, gbuffer_geometric_normal_, gbuffer_emissive_, gbuffer_specular_ },
		&depth_texture);
	command_list.clearRenderTarget(*gbuffer_base_color_, 0.0f, 0.0f, 0.0f, 0.0f);
	command_list.clearRenderTarget(*gbuffer_normal_, 0.0f, 0.0f, 0.0f, 0.0f);
	command_list.clearRenderTarget(*gbuffer_material_, 0.0f, 0.0f, 0.0f, 0.0f);
	command_list.clearRenderTarget(*gbuffer_motion_, 0.0f, 0.0f, 0.0f, 0.0f);
	command_list.clearRenderTarget(*gbuffer_geometric_normal_, 0.0f, 0.0f, 0.0f, 0.0f);
	command_list.clearRenderTarget(*gbuffer_emissive_, 0.0f, 0.0f, 0.0f, 0.0f);
	command_list.clearRenderTarget(*gbuffer_specular_, 0.0f, 0.0f, 0.0f, 0.0f);
	if (!passes.depth_prepass)
	{
		command_list.clearDepthStencil(depth_texture);
	}
	if (passes.gbuffer)
	{
		const StaticMeshPipelines& pipelines = passes.depth_prepass ? gbuffer_pipelines_ : gbuffer_depth_write_pipelines_;
		const StaticMeshPipelines& foliage_pipelines = passes.depth_prepass ? foliage_gbuffer_pipelines_ : foliage_gbuffer_depth_write_pipelines_;
		const StaticMeshPipelines& terrain_pipelines = passes.depth_prepass ? terrain_gbuffer_pipelines_ : terrain_gbuffer_depth_write_pipelines_;
		command_list.setFullscreenViewport(depth_texture);
		if (gpu_meshes)
		{
			const StaticMeshPipelines& gpu_pipelines = passes.depth_prepass ? gpu_mesh_pipelines_.gbuffer : gpu_mesh_pipelines_.gbuffer_depth_write;
			const StaticMeshPipelines& batched_pipelines =
				passes.depth_prepass ? gpu_mesh_pipelines_.batched_gbuffer : gpu_mesh_pipelines_.batched_gbuffer_depth_write;
			drawGpuMeshInstances(command_list, *gpu_meshes, view_projection, gpu_pipelines, nullptr, &batched_pipelines);
		}
		drawStaticMeshGBuffer(command_list, meshes, view_projection, pipelines, foliage_pipelines, motion_frame, &lod_view);
		drawTerrainGBuffer(command_list, terrain, view_projection, terrain_pipelines, layers);
	}
	command_list.transitionTexture(*gbuffer_base_color_, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	command_list.transitionTexture(*gbuffer_normal_, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	command_list.transitionTexture(*gbuffer_material_, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	command_list.transitionTexture(*gbuffer_motion_, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	command_list.transitionTexture(*gbuffer_geometric_normal_, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	command_list.transitionTexture(*gbuffer_emissive_, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	command_list.transitionTexture(*gbuffer_specular_, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	render_device_.submitCommandList(command_list);
}


#ifndef BOREAL_DEPLOY
void DeferredRenderer::pickMesh(const scene::Scene& scene, const StaticMeshDrawList& draws, const math::Matrix4x4& view_projection,
	const MeshLodView& lod_view)
{
	ITexture& depth = *depth_texture_;
	if (draws.empty() || pick_x_ >= depth.getWidth() || pick_y_ >= depth.getHeight())
	{
		return;
	}
	ASSERT_MSG_RETURN_VOID(draws.size() < (1u << 24), "Too many draws for exact float picking IDs");

	if (!picking_target_ || picking_target_->getWidth() != depth.getWidth() || picking_target_->getHeight() != depth.getHeight())
	{
		GpuResourceManager& resources = render_device_.getResourceManager();
		ITexture::Desc desc = {};
		desc.width = depth.getWidth();
		desc.height = depth.getHeight();
		desc.format = ETextureFormat::kR32_Float;
		desc.render_target = true;
		ITexture* target = resources.createTexture(desc);
		ASSERT_MSG_RETURN_VOID(target, "Failed to allocate the object ID target");
		if (picking_target_)
		{
			resources.releaseTexture(*picking_target_);
		}
		picking_target_ = target;
	}

	ITexture& target = *picking_target_;
	ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, "Viewport object IDs");
	commands.transitionTexture(target, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	commands.setRenderTarget(target, &depth);
	commands.clearRenderTarget(target, 0.0f, 0.0f, 0.0f, 0.0f);
	commands.setFullscreenViewport(target);
	const int32_t x = static_cast<int32_t>(pick_x_);
	const int32_t y = static_cast<int32_t>(pick_y_);
	commands.setScissorRect(x, y, x + 1, y + 1);
	drawStaticMeshIds(commands, draws, view_projection, picking_pipelines_, lod_view);
	commands.transitionTexture(target, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	render_device_.submitCommandList(commands);

	const float id = render_device_.readFloatTexturePixel(target, pick_x_, pick_y_);
	if (id >= 1.0f && id <= static_cast<float>(draws.size()))
	{
		const StaticMeshDraw& draw = draws[static_cast<size_t>(id) - 1];
		pick_result_ = { scene.getStaticMeshActors()[draw.actor_index], draw.node_index };
	}
}


void DeferredRenderer::drawWorldGrid(const scene::Camera& camera, ITexture& scene_color, float spacing)
{
	struct GridConstants
	{
		math::Matrix4x4 view_projection;
		math::Vector3 camera_position;
		float spacing;
	};
	static_assert(sizeof(GridConstants) == 20 * sizeof(uint32_t));
	constexpr uint32_t kConstantCount = sizeof(GridConstants) / sizeof(uint32_t);
	if (!world_grid_pipeline_)
	{
		GraphicsPipelineDesc desc = {};
		desc.shader_state.shader_name = "editor_grid";
		desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, kConstantCount);
		desc.output_merger_state.addRenderTarget(kSceneLightingFormat, EBlendMode::kAlpha);
		desc.output_merger_state.depth_stencil.format = kSceneDepthFormat;
		desc.output_merger_state.depth_stencil.depth_write = false;
		desc.output_merger_state.depth_stencil.depth_func = EDepthFunc::kLessEqual;
		world_grid_pipeline_ = pipeline_state_manager_.createPipelineState(desc);
		if (!world_grid_pipeline_)
		{
			world_grid_pipeline_unavailable_ = true;
			return;
		}
	}

	const GridConstants constants = { camera.getViewProjectionMatrix(), camera.getPosition(), spacing };
	ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, "Viewport grid");
	commands.transitionTexture(scene_color, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	commands.setRenderTarget(scene_color, depth_texture_);
	commands.setFullscreenViewport(scene_color);
	commands.setPipelineState(*world_grid_pipeline_);
	commands.setGraphicsRoot32BitConstants(0, kConstantCount, &constants);
	commands.draw(6, 0);
	commands.transitionTexture(scene_color, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	render_device_.submitCommandList(commands);
}
#endif


}  // namespace render
