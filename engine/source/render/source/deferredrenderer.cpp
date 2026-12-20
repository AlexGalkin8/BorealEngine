#include "deferredrenderer.hpp"
#include "lightingplan.hpp"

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
#include <optional>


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

// Lives on the render stack. The culling result must outlive geometry, shadows and translucent draws.
struct DeferredRenderer::FrameContext
{
	const scene::Scene& scene;
	scene::Camera camera;
	const RenderPassSettings& passes;
	ITexture& depth_texture;
	StaticMeshDrawLists& draws;
	MeshMotionFrame motion_frame;

#ifndef BOREAL_DEPLOY
	std::shared_ptr<scene::StaticMeshActor> isolated_actor;
#endif
	bool rendering_isolated_actor = false;
	TerrainMeshes terrain_draws{};
	FoliageInstances foliage_instances{};
	bool render_terrain_in_gbuffer = false;
	bool render_foliage_in_gbuffer = false;
	math::Vector2 jitter_pixels{};
	bool use_gpu_culling = false;
	std::optional<GpuMeshCullingOutput> culling;

	EnvironmentTextures environment{};
	const ITexture* specular_brdf_lut = nullptr;
	LightingPlan plan{};
	LightingPaths paths{};
	SoftwareGiLights software_gi_lights{};
	SoftwareGiSky software_gi_sky{};
	SoftwareGiSky specular_sky{};

	bool use_point_shadows = false;
	bool draw_translucency = false;
	bool show_shadow_map = false;
	bool has_shadow = false;
	PointShadowOutput point_shadows{};

	const ITexture* screen_depth_pyramid = nullptr;
	bool early_ssr_ready = false;
	PairedPrimaryRays paired{};
	DiffuseSkyResult diffuse_sky{};
	bool use_screen_ao = false;
	const ITexture* ambient_visibility = nullptr;
	const ITexture* software_gi_output = nullptr;
	const ITexture* sky_radiance = nullptr;
	const ITexture* software_specular = nullptr;
	bool ssr_ready = false;
	bool composite_ssr = false;
	bool composite_reflections = false;

	const GpuMeshCullingOutput* gpuMeshes() const
	{
		return culling ? &*culling : nullptr;
	}
};


void DeferredRenderer::render(const scene::Scene& scene, const scene::Camera& scene_camera, ITexture& output_target, ERenderOutput output,
	float delta_seconds)
{
	PROFILE_CPU("Deferred renderer");
	PROFILE_GPU_TIMING_FRAME();

	FrameContext frame{ scene, scene_camera, render_settings_.passes, *depth_texture_, scene_mesh_draws_, { previous_view_projection_, 0, 0 } };
	beginFrame(frame);
	prepareScene(frame);
	renderGeometry(frame);
	prepareLighting(frame);
	renderShadows(frame);

	const SoftwareGiReceivers receivers = prepareLightingInputs(frame);
	renderDeferredLighting(frame);
	renderIndirectLighting(frame, receivers);
	renderSky(frame);
	ITexture& scene_color = renderReflections(frame, receivers);
	renderTranslucency(frame, scene_color);
	renderPostprocess(frame, scene_color, output_target, output, delta_seconds);
	endFrame(frame);
}


void DeferredRenderer::beginFrame(const FrameContext& frame)
{
	if (radeon_rays_scene_)
	{
		radeon_rays_scene_->tracer().setCompactionMode(frame.passes.ray_compaction);
		radeon_rays_scene_->tracer().setSortingMode(frame.passes.ray_sorting);
		radeon_rays_scene_->setBvhMode(frame.passes.ray_tracing_bvh_mode, frame.passes.ray_tracing_cluster_triangles,
			frame.passes.ray_tracing_leaf_triangles);
	}
#ifndef BOREAL_DEPLOY
	++ray_trace_frame_;
	if (radeon_rays_scene_)
	{
		radeon_rays_scene_->tracer().beginStats(ray_trace_stats_enabled_, ray_trace_frame_, bvh_traversal_stats_enabled_);
	}
#endif
}


void DeferredRenderer::prepareScene(FrameContext& frame)
{
#ifndef BOREAL_DEPLOY
	ModelUploadTimings upload_timings;
	ModelUploadTimingScope prepare_timing_scope(upload_timings);
	const std::chrono::steady_clock::time_point prepare_start = std::chrono::steady_clock::now();
#endif
	frame.scene.prepareStaticMeshResources();
#ifndef BOREAL_DEPLOY
	if (placement_preview_)
	{
		frame.scene.getResourceManager().prepareActorModels(*placement_preview_);
	}
#endif
	const FenceValue upload_fence = render_mesh_cache_->prepareModels(frame.scene.getResourceManager());
#ifndef BOREAL_DEPLOY
	const std::chrono::steady_clock::duration model_prepare_time = std::chrono::steady_clock::now() - prepare_start;
	prepare_timing_scope.finish();
#endif

	const scene::Terrain* terrain = frame.scene.getTerrain();
#ifndef BOREAL_DEPLOY
	frame.isolated_actor = isolated_actor_.lock();
	frame.rendering_isolated_actor = frame.isolated_actor != nullptr;
	if (frame.rendering_isolated_actor)
	{
		terrain = nullptr;
	}
#endif
	frame.terrain_draws = render_mesh_cache_->prepareTerrain(
		terrain, frame.scene.getTerrainMaterial(), frame.scene.getTerrainCover(), render_device_, terrain_last_use_);
	const std::shared_ptr<const scene::FoliageLayer>& foliage = frame.scene.getFoliage();
	frame.foliage_instances = render_mesh_cache_->prepareFoliage(
		frame.terrain_draws.meshes.empty() ? nullptr : frame.scene.getTerrainSnapshot(), foliage, foliage_last_use_);
	frame.render_terrain_in_gbuffer = frame.passes.gbuffer && !frame.terrain_draws.meshes.empty();
	frame.render_foliage_in_gbuffer = frame.passes.gbuffer && frame.foliage_instances.count != 0;
	const bool use_jitter = frame.passes.taa_jitter && PostprocessPass::isTaaActive(render_settings_.debug_view, frame.passes);
	if (use_jitter != used_taa_jitter_ || frame.render_terrain_in_gbuffer != rendered_terrain_last_frame_ || frame.terrain_draws.changed ||
		frame.render_foliage_in_gbuffer != rendered_foliage_last_frame_ || frame.foliage_instances.changed)
	{
		invalidateMotionHistory();
		used_taa_jitter_ = use_jitter;
	}

	frame.jitter_pixels = use_jitter ? postprocess_pass_->getTaaJitterPixels() : math::Vector2{};
	if (use_jitter)
	{
		frame.camera.setProjectionJitter({
			2.0f * frame.jitter_pixels.x / static_cast<float>(render_settings_.render_width),
			-2.0f * frame.jitter_pixels.y / static_cast<float>(render_settings_.render_height)
			});
	}

	frame.environment = environment_lighting_cache_->getOrCreate(frame.scene.getEnvironmentPath());
	frame.specular_brdf_lut = environment_lighting_cache_->getSpecularBrdfLut();
	bool preview_sky = false;
#ifndef BOREAL_DEPLOY
	preview_sky = getPassResourcePreview() == EPassMapResource::kDiffuseSkyIrradiance;
#endif
	frame.plan = planLighting(frame.passes, render_settings_.debug_view, render_settings_.lighting_model, {
		frame.rendering_isolated_actor, frame.specular_brdf_lut != nullptr, frame.environment.radiance != nullptr,
		frame.environment.diffuse_irradiance != nullptr, frame.scene.getDiffuseIblIntensity(), preview_sky
	});

#ifndef BOREAL_DEPLOY
	ModelUploadTimingScope draw_list_timing_scope(upload_timings);
	const std::chrono::steady_clock::time_point draw_list_start = std::chrono::steady_clock::now();
#endif
	updateMeshDraws(frame, upload_fence);
#ifndef BOREAL_DEPLOY
	draw_list_timing_scope.finish();
	if (upload_fence != 0)
	{
		const std::chrono::steady_clock::duration draw_list_time = std::chrono::steady_clock::now() - draw_list_start;
		const double milliseconds = std::chrono::duration<double, std::milli>(model_prepare_time + draw_list_time).count();
		LOG_INFO("Render", "Prepared model resources and draw lists for '{}' in {:.2f} ms.", frame.scene.getName(), milliseconds);
		LOG_INFO("Render", "Model upload for '{}': texture preparation {:.2f} ms, texture creation {:.2f} ms, "
			"buffer creation {:.2f} ms, buffer upload {:.2f} ms, texture staging {:.2f} ms, recording and submission {:.2f} ms, "
			"synchronous texture wait {:.2f} ms (fence wait {:.2f} ms).", frame.scene.getName(), upload_timings.texture_preparation_ms,
			upload_timings.texture_creation_ms, upload_timings.buffer_creation_ms,
			upload_timings.buffer_upload_ms, upload_timings.texture_staging_ms, upload_timings.texture_submit_ms,
			upload_timings.texture_wait_ms, upload_timings.fence_wait_ms);
	}
#endif
}


void DeferredRenderer::updateMeshDraws(FrameContext& frame, FenceValue upload_fence)
{
	const std::shared_ptr<const scene::StaticMeshChanges> mesh_changes = frame.scene.getStaticMeshChanges();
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
	rebuild_meshes |= !same_actor(cached_isolated_actor_, frame.isolated_actor) || cached_isolated_node_ != isolated_node_ ||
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
		scene_mesh_draws_ = buildStaticMeshDrawLists(frame.scene, *render_mesh_cache_,
			mesh_history_valid_ ? scene_mesh_transforms_ : empty_transforms, mesh_frame_index, current_transforms
#ifndef BOREAL_DEPLOY
			, frame.isolated_actor, isolated_node_, placement_preview_
#endif
		);
		opaque_mesh_count_ = scene_mesh_draws_.opaque.size();
		scene_mesh_transforms_ = std::move(current_transforms);
		scene_mesh_changes_ = mesh_changes;
		mesh_resources_changed_ = scene_mesh_draws_.allocation_failed;
		++mesh_snapshot_version_;
#ifndef BOREAL_DEPLOY
		cached_isolated_actor_ = frame.isolated_actor;
		cached_isolated_node_ = isolated_node_;
		cached_placement_preview_ = placement_preview_;
		cached_preview_revision_ = placement_preview_ ? placement_preview_->getMeshRevision() : 0;
#endif
	}
	cached_scene_mesh_revision_ = mesh_changes->revision;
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
	frame.motion_frame.frame_index = mesh_frame_index;
	frame.motion_frame.history_valid = mesh_history_valid_ ? 1u : 0u;
	if (frame.foliage_instances.count != 0)
	{
		const MotionTransformConstants motion{ previous_view_projection_, rendered_foliage_last_frame_ ? 1u : 0u };
		appendFoliageDraws(frame.draws.opaque, *frame.scene.getFoliage()->model, *render_mesh_cache_, frame.foliage_instances, motion);
	}
	const MotionTransformConstants terrain_motion = { previous_view_projection_, rendered_terrain_last_frame_ ? 1u : 0u };
	frame.draws.opaque.reserve(frame.draws.opaque.size() + frame.terrain_draws.meshes.size());
	for (const RenderMesh& mesh : frame.terrain_draws.meshes)
	{
		frame.draws.opaque.emplace_back(mesh, math::Matrix4x4::identity(), terrain_motion);
	}
}


void DeferredRenderer::renderGeometry(FrameContext& frame)
{
	const math::Matrix4x4& view_projection = frame.camera.getViewProjectionMatrix();
	const math::Matrix4x4& view = frame.camera.getViewMatrix();
	const math::Matrix4x4& projection = frame.camera.getProjectionMatrix();
	const float projection_scale_x = std::abs(projection.m00) * static_cast<float>(depth_texture_->getWidth());
	const float projection_scale_y = std::abs(projection.m11) * static_cast<float>(depth_texture_->getHeight());
	const MeshLodView lod_view{ { view.m20, view.m21, view.m22, view.m23 }, 0.5f * std::max(projection_scale_x, projection_scale_y),
		frame.camera.getNearPlane() };

	const std::span<const StaticMeshDraw> opaque = frame.draws.opaque;
	frame.use_gpu_culling = gpu_mesh_culling_pass_ && frame.passes.gpu_mesh_culling &&
		(frame.passes.depth_prepass || frame.passes.gbuffer || (frame.passes.forward_translucency && !frame.draws.translucent.empty()));
#ifndef BOREAL_DEPLOY
	if (gpu_mesh_culling_pass_ && !frame.use_gpu_culling)
	{
		gpu_mesh_culling_pass_->resetStats();
	}
#endif
	const GpuMeshDrawSettings draw_settings{
		.sort_depth = frame.passes.gpu_sorting && (frame.passes.depth_prepass || frame.passes.gbuffer),
		.batch_depth = frame.passes.depth_prepass,
		.batch_gbuffer = frame.passes.gbuffer && gpu_mesh_pipelines_.batched_gbuffer.variants[0],
	};
	if (frame.use_gpu_culling)
	{
		const auto result = gpu_mesh_culling_pass_->execute(opaque.first(opaque_mesh_count_), frame.draws.translucent,
			view_projection, lod_view, frame.motion_frame, mesh_snapshot_version_, mesh_instance_version_, mesh_transform_updates_,
			draw_settings, *default_white_texture_);
		if (result)
		{
			frame.culling.emplace(*result);
		}
	}
	const std::span<const StaticMeshDraw> camera_draws = frame.gpuMeshes() ? opaque.subspan(opaque_mesh_count_) : opaque;
	if (frame.passes.depth_prepass)
	{
		depthPrepass(camera_draws, view_projection, frame.gpuMeshes(), lod_view);
	}
	if (frame.gpuMeshes() && frame.passes.depth_prepass && frame.passes.gbuffer && frame.passes.gpu_occlusion_culling)
	{
		if (!occlusion_depth_pyramid_initialized_)
		{
			occlusion_depth_pyramid_ = ScreenSpaceDepthPyramid::create(render_device_, true);
			occlusion_depth_pyramid_initialized_ = true;
		}
		const ITexture* hierarchy = occlusion_depth_pyramid_
			? occlusion_depth_pyramid_->execute(frame.depth_texture, "GPU occlusion depth hierarchy") : nullptr;
		if (hierarchy)
		{
			const auto filtered = gpu_mesh_culling_pass_->execute(opaque.first(opaque_mesh_count_), frame.draws.translucent,
				view_projection, lod_view, frame.motion_frame, mesh_snapshot_version_, mesh_instance_version_, mesh_transform_updates_,
				draw_settings, *default_white_texture_, hierarchy);
			if (filtered)
			{
				frame.culling.emplace(*filtered);
			}
		}
	}
	const size_t terrain_count = frame.terrain_draws.meshes.size();
	gBufferPass(camera_draws.first(camera_draws.size() - terrain_count), camera_draws.last(terrain_count),
		frame.terrain_draws, view_projection, frame.gpuMeshes(), frame.motion_frame, lod_view);
#ifndef BOREAL_DEPLOY
	if (pick_x_ != UINT32_MAX && frame.passes.gbuffer)
	{
		pickMesh(frame.scene, frame.draws.opaque, view_projection, lod_view);
	}
#endif
}


void DeferredRenderer::prepareLighting(FrameContext& frame)
{
	const std::vector<scene::PointLight>& point_lights = frame.scene.getPointLights();
	const scene::DirectionalLight& sun = frame.scene.getDirectionalLight();
	bool diffuse_ready = false;
	bool software_gi_scene_ready = false;
	frame.software_gi_sky = {
		(frame.passes.software_gi_sky_bounce || frame.plan.show_gi_sky) ? frame.environment.radiance : nullptr,
		frame.scene.getDiffuseIblIntensity(), frame.plan.show_gi_sky
	};
	if (frame.plan.wants_software_gi || frame.plan.wants_software_specular)
	{
		const auto light = std::ranges::find_if(point_lights, isPointLightActive);
		frame.software_gi_lights = SoftwareGiPass::makeLights(light != point_lights.end() ? &*light : nullptr, sun, frame.passes.directional_shadows);
		const bool prepare_diffuse_gi = frame.plan.wants_software_gi &&
			(frame.software_gi_lights.active() || frame.software_gi_sky.active() || frame.plan.show_gi_sky);
		if (prepare_diffuse_gi || frame.plan.wants_software_specular)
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
				software_gi_pass_->prepareScene(std::span(frame.draws.opaque).first(opaque_mesh_count_), ray_geometry_version_,
					mesh_snapshot_version_, frame.passes.ray_tracing_geometry_lod);
			diffuse_ready = prepare_diffuse_gi && software_gi_scene_ready &&
				software_gi_pass_->prepareDiffuse();
		}
	}
	frame.paths = resolveLightingPaths(frame.plan, frame.passes, software_gi_scene_ready, diffuse_ready);
	if (software_gi_pass_ && !frame.paths.use_software_gi)
	{
		software_gi_pass_->invalidatePixelHistory();
	}
}


void DeferredRenderer::renderShadows(FrameContext& frame)
{
	const std::vector<scene::PointLight>& point_lights = frame.scene.getPointLights();
	const scene::DirectionalLight& sun = frame.scene.getDirectionalLight();
	const auto* gpu_meshes = frame.gpuMeshes();
	const std::span<const StaticMeshDraw> opaque = frame.draws.opaque;
	frame.use_point_shadows = frame.passes.point_shadows && frame.passes.point_shadow_strength_percent > 0 &&
		frame.passes.deferred_lighting && frame.passes.gbuffer && frame.plan.view != EDebugRenderView::kDiffuseIblOnly;
	if (frame.use_point_shadows)
	{
		buildPointLightOrder(point_lights, frame.camera.getPosition(), point_shadow_order_, true);
	}
	const bool sun_casts_shadows =
		frame.passes.directional_shadows && sun.enabled && sun.intensity > 0.0f && sun.direction_to_light.lengthSq() > 0.0f;
	const uint32_t point_shadow_budget = frame.scene.getPointShadowMapBudget();
	const size_t point_shadow_count = std::min<size_t>(point_shadow_budget, point_shadow_order_.size());
	const bool cull_cascades = sun_casts_shadows && std::min(sun.cascade_shadow_distance, frame.camera.getFarPlane()) > frame.camera.getNearPlane()
		&& directional_shadow_pass_->supportsCascadeCulling();
	const ShadowDrawBatchView shadow_batch = sun_casts_shadows || (frame.use_point_shadows && point_shadow_count > 0)
		? shadow_draw_batch_.prepare(opaque.first(opaque_mesh_count_), mesh_instance_version_, cull_cascades) : ShadowDrawBatchView{};
	// Reflection previews sample opaque lighting. Other views may need to keep shadows for translucent receivers.
	frame.draw_translucency = frame.passes.forward_translucency && !frame.plan.show_reflection_color && !frame.plan.show_reflection_debug &&
		!frame.plan.isolate_lighting && !frame.draws.translucent.empty();
	frame.show_shadow_map = frame.passes.directional_shadows && render_settings_.debug_view == EDebugRenderView::kShadowMap;
	const TranslucentShadowReceivers translucent_receivers{
		gpu_meshes ? &gpu_meshes->transforms : nullptr,
		gpu_meshes ? gpu_meshes->opaque_count : 0u,
		frame.draw_translucency ? static_cast<uint32_t>(frame.draws.translucent.size()) : 0u
	};
	frame.has_shadow = frame.passes.directional_shadows && directional_shadow_pass_->execute(
		sun, frame.camera, frame.depth_texture, *gbuffer_normal_, frame.show_shadow_map, frame.passes.gbuffer,
		frame.draws.opaque, shadow_batch, translucent_receivers);

	frame.point_shadows = frame.use_point_shadows
		? point_shadow_pass_->execute(point_lights, point_shadow_order_, frame.draws.opaque, point_shadow_budget, shadow_batch)
		: PointShadowOutput{};
}


bool DeferredRenderer::traceReflections(const FrameContext& frame)
{
	return screen_space_reflections_pass_->execute(frame.camera, { frame.depth_texture, *gbuffer_normal_, *gbuffer_material_,
		frame.paths.ssr_hierarchy ? frame.screen_depth_pyramid : nullptr, gbuffer_geometric_normal_ },
		frame.passes.ssr_max_trace_distance, frame.passes.ssr_noise_pattern, frame.passes.ssr_step_count);
}


SoftwareGiReceivers DeferredRenderer::prepareLightingInputs(FrameContext& frame)
{
	if (frame.paths.ssgi_hierarchy || frame.paths.ssr_hierarchy)
	{
		if (!screen_space_depth_pyramid_initialized_)
		{
			screen_space_depth_pyramid_ = ScreenSpaceDepthPyramid::create(render_device_);
			screen_space_depth_pyramid_initialized_ = true;
		}
		if (screen_space_depth_pyramid_)
		{
			const char* name = frame.paths.ssgi_hierarchy ? (frame.paths.hybrid_diffuse ? "Indirect Diffuse/Depth hierarchy" : "SSGI depth hierarchy")
				: "SSR depth hierarchy";
			frame.screen_depth_pyramid = screen_space_depth_pyramid_->execute(frame.depth_texture, name);
		}
	}

	// SSR traversal reads only the G-buffer, so its hit confidence can be consumed by both independent and paired specular rays.
	frame.early_ssr_ready = frame.paths.hybrid_specular && traceReflections(frame);
	const SoftwareGiReceivers gi_receivers{
		frame.depth_texture, *gbuffer_normal_, *gbuffer_base_color_, *gbuffer_material_, *gbuffer_emissive_, *gbuffer_specular_, *gbuffer_motion_,
		gbuffer_geometric_normal_, &deferred_lighting_pass_->getSpecularResponse(),
		frame.has_shadow && frame.passes.software_gi_sun_csm ? directional_shadow_pass_.get() : nullptr,
		frame.early_ssr_ready ? &screen_space_reflections_pass_->getHitTexture() : nullptr,
		frame.early_ssr_ready ? scene_lighting_hdr_ : nullptr,
		frame.paths.hybrid_diffuse ? &deferred_lighting_pass_->getSsgiSourceLighting() : nullptr,
		frame.paths.ssgi_hierarchy ? frame.screen_depth_pyramid : nullptr,
		frame.early_ssr_ready && frame.paths.ssr_hierarchy && frame.screen_depth_pyramid
	};
	frame.specular_sky = { frame.environment.radiance, frame.scene.getDiffuseIblIntensity() };
	frame.paired = frame.paths.pair_primary_rays
		? software_gi_pass_->preparePairedPrimary(frame.camera, gi_receivers, frame.software_gi_lights,
			frame.software_gi_sky, frame.specular_sky, frame.passes, frame.paths.share_primary_rays)
		: PairedPrimaryRays{};
	frame.diffuse_sky = frame.paths.trace_sky_irradiance
		? deferred_lighting_pass_->traceDiffuseSky(frame.camera, frame.depth_texture, *gbuffer_normal_, *gbuffer_geometric_normal_,
			*frame.environment.radiance, std::span(frame.draws.opaque).first(opaque_mesh_count_), ray_geometry_version_, mesh_snapshot_version_,
			*gbuffer_motion_, frame.motion_frame, frame.passes, getRadeonRaysScene(), frame.paths.share_primary_rays, frame.paths.hybrid_diffuse,
			frame.paths.ssgi_hierarchy ? frame.screen_depth_pyramid : nullptr, frame.paired)
		: DiffuseSkyResult{};
	if (frame.paired && frame.paths.share_primary_rays && frame.diffuse_sky.primary.rays != frame.paired.diffuse.rays)
	{
		frame.paired = !frame.diffuse_sky.primary
			? software_gi_pass_->preparePairedPrimary(frame.camera, gi_receivers, frame.software_gi_lights, frame.software_gi_sky,
				frame.specular_sky, frame.passes, false)
			: PairedPrimaryRays{};
	}
	const bool show_ambient_occlusion = frame.plan.view == EDebugRenderView::kAmbientOcclusion;
	frame.use_screen_ao = frame.paths.use_diffuse_ibl && !frame.diffuse_sky.texture;
	frame.ambient_visibility = default_white_texture_;
	if (frame.passes.ambient_occlusion && (show_ambient_occlusion || frame.use_screen_ao))
	{
		ambient_occlusion_pass_->execute(frame.camera, { frame.depth_texture, *gbuffer_normal_, *gbuffer_material_, *gbuffer_motion_ }, frame.passes);
		const bool filtered = render_settings_.ambient_occlusion == EAmbientOcclusion::kXeGtao
			? frame.passes.xegtao_denoise != EXeGtaoDenoise::kOff : frame.passes.ambient_occlusion_blur;
		frame.ambient_visibility = &ambient_occlusion_pass_->getOutput(filtered);
	}
	else
	{
		ambient_occlusion_pass_->invalidateHistory();
	}
	return gi_receivers;
}


void DeferredRenderer::renderDeferredLighting(const FrameContext& frame)
{
	if (frame.passes.deferred_lighting && !frame.plan.show_gi_sky)
	{
		const DeferredLightingInputs lighting_inputs = {
			frame.depth_texture, *gbuffer_base_color_,
			*gbuffer_normal_, *gbuffer_material_, *gbuffer_geometric_normal_, *gbuffer_emissive_, *gbuffer_specular_,
			*frame.ambient_visibility,
			frame.has_shadow ? directional_shadow_pass_->getOutput() : *default_white_texture_,
			*default_white_texture_,
			*default_black_cube_,
			frame.environment.diffuse_irradiance,
			frame.diffuse_sky,
			frame.environment.specular_radiance,
			frame.specular_brdf_lut,
			frame.point_shadows.maps,
		};

		deferred_lighting_pass_->execute(
			frame.scene, frame.camera, render_settings_.lighting_model, lighting_inputs,
			*scene_lighting_hdr_, frame.passes, frame.paths.output_reflection_inputs, frame.paths.output_ssgi_source, frame.plan.view);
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
}


void DeferredRenderer::renderIndirectLighting(FrameContext& frame, const SoftwareGiReceivers& gi_receivers)
{
	if (frame.paths.use_ssgi)
	{
		global_illumination_pass_->execute(frame.camera, {
			frame.depth_texture, *gbuffer_normal_, deferred_lighting_pass_->getSsgiSourceLighting(), *gbuffer_base_color_, *gbuffer_material_,
			*gbuffer_geometric_normal_, *gbuffer_emissive_, *gbuffer_specular_, *gbuffer_motion_,
			frame.paths.ssgi_hierarchy ? frame.screen_depth_pyramid : nullptr
		}, previous_view_projection_, frame.passes, render_settings_.lighting_model);
		if (!frame.plan.show_indirect)
		{
			global_illumination_pass_->composite(*scene_lighting_hdr_);
		}
	}
	else
	{
		global_illumination_pass_->invalidateHistory();
		if (frame.plan.show_indirect)
		{
			global_illumination_pass_->clearOutput(frame.plan.show_ssgi_raw);
		}
	}

	auto diffuse_primary = frame.diffuse_sky.primary ? frame.diffuse_sky.primary : frame.paired.diffuse;
	if (frame.paired && frame.passes.pair_gi_specular_shadows)
	{
		software_gi_pass_->preparePairedShadows(gi_receivers, frame.software_gi_lights, frame.software_gi_sky, frame.specular_sky, frame.passes,
			diffuse_primary, frame.paired.specular);
	}
	frame.software_gi_output = frame.paths.use_software_gi
		? software_gi_pass_->resolve(frame.camera, gi_receivers, frame.plan.show_indirect ? nullptr : scene_lighting_hdr_,
			frame.software_gi_lights, frame.software_gi_sky, frame.passes, diffuse_primary)
		: nullptr;
}


void DeferredRenderer::renderSky(FrameContext& frame)
{
	const scene::DirectionalLight& sun = frame.scene.getDirectionalLight();
	const bool show_sun_disk = frame.scene.showsSunDisk() && frame.scene.hasDirectionalLight() && sun.enabled &&
		sun.intensity > 0.0f && sun.direction_to_light.lengthSq() > 0.0f;
	frame.sky_radiance = frame.environment.radiance ? frame.environment.radiance : (show_sun_disk ? default_black_texture_ : nullptr);
	if (frame.passes.sky && !frame.plan.isolate_lighting && frame.sky_radiance)
	{
		sky_pass_->execute(frame.camera, frame.depth_texture, *scene_lighting_hdr_, *frame.sky_radiance, show_sun_disk ? &sun : nullptr);
	}
}


ITexture& DeferredRenderer::renderReflections(FrameContext& frame, const SoftwareGiReceivers& gi_receivers)
{
	frame.software_specular = frame.paths.trace_software_specular
		? software_gi_pass_->resolveSpecular(frame.camera, gi_receivers, frame.software_gi_lights, frame.specular_sky, frame.passes,
			frame.paired.specular)
		: nullptr;
	if (software_gi_pass_ && !frame.software_specular)
	{
		software_gi_pass_->invalidateSpecularHistory();
	}

	frame.ssr_ready = frame.paths.hybrid_specular ? frame.early_ssr_ready : (frame.paths.trace_reflections && traceReflections(frame));
	frame.composite_ssr = frame.plan.wants_ssr && frame.ssr_ready;
	frame.composite_reflections = frame.composite_ssr || frame.software_specular || frame.plan.show_reflection_debug;
	const EReflectionCompositeOutput reflection_output = frame.plan.show_reflection_sources ? EReflectionCompositeOutput::kSources :
		(frame.plan.show_software_specular ? EReflectionCompositeOutput::kSoftwareSpecular : EReflectionCompositeOutput::kSceneColor);
	const ITexture& reflection_ibl = frame.paths.output_reflection_inputs ? deferred_lighting_pass_->getSpecularIbl() : *default_black_texture_;
	ITexture& scene_color_hdr = frame.composite_reflections
		? screen_space_reflections_pass_->composite(*scene_lighting_hdr_, reflection_ibl, deferred_lighting_pass_->getSpecularResponse(),
			frame.software_specular, frame.composite_ssr, frame.early_ssr_ready && frame.software_specular, reflection_output)
		: *scene_lighting_hdr_;
#ifndef BOREAL_DEPLOY
	if (viewport_grid_spacing_ > 0.0f && !world_grid_pipeline_unavailable_ && !frame.plan.show_indirect && !frame.plan.show_reflection_debug)
	{
		drawWorldGrid(frame.camera, scene_color_hdr, viewport_grid_spacing_);
	}
#endif
	return scene_color_hdr;
}


void DeferredRenderer::renderTranslucency(const FrameContext& frame, ITexture& scene_color_hdr)
{
	if (frame.draw_translucency)
	{
		const ForwardTranslucencyInputs inputs = {
			frame.environment.diffuse_irradiance ? *frame.environment.diffuse_irradiance : *default_white_texture_,
			frame.environment.diffuse_irradiance ? frame.scene.getDiffuseIblIntensity() : 0.0f,
			frame.depth_texture, scene_color_hdr,
			frame.has_shadow ? directional_shadow_pass_->getShadowMap() : *default_white_texture_,
			frame.has_shadow ? &directional_shadow_pass_->getSamplingConstants() : nullptr
		};
		forward_translucency_pass_->execute(frame.draws.translucent, frame.camera, frame.scene.getDirectionalLight(), inputs,
			frame.passes.gpu_sorting ? frame.gpuMeshes() : nullptr, mesh_snapshot_version_, translucent_version_);
	}
}


void DeferredRenderer::renderPostprocess(const FrameContext& frame, ITexture& scene_color_hdr, ITexture& output_target,
	ERenderOutput output, float delta_seconds)
{
	ITexture& shadow_visibility = frame.has_shadow ? directional_shadow_pass_->getOutput() : *default_white_texture_;
	ITexture& shadow_debug_source = frame.show_shadow_map ? directional_shadow_pass_->getShadowMap() : shadow_visibility;

	const ITexture* indirect_output = frame.plan.show_gi_sky ? scene_lighting_hdr_ : frame.software_gi_output;
	const PostprocessInputs postprocess_inputs = {
		frame.plan.show_indirect
			? (indirect_output ? *indirect_output : global_illumination_pass_->getOutput(frame.plan.show_ssgi_raw)) : scene_color_hdr,
		frame.depth_texture,
		*gbuffer_base_color_,
		*gbuffer_normal_,
		*gbuffer_material_,
		*frame.ambient_visibility,
		*gbuffer_motion_,
		shadow_debug_source,
		frame.plan.show_reflections ? screen_space_reflections_pass_->getHitTexture() : *scene_lighting_hdr_,
		frame.jitter_pixels,
		frame.camera.getNearPlane(),
		frame.camera.getFarPlane()
	};
	const EDebugRenderView postprocess_view = frame.plan.show_reflection_sources ? EDebugRenderView::kLightingHDR : render_settings_.debug_view;
	postprocess_pass_->execute(postprocess_inputs, output_target, postprocess_view, frame.passes, output, delta_seconds);

#ifndef BOREAL_DEPLOY
	pass_map_.record({
		.settings = render_settings_,
		.plan = frame.plan,
		.paths = frame.paths,
		.inputs = postprocess_inputs,
		.postprocess = *postprocess_pass_,
		.lighting = *deferred_lighting_pass_,
		.ssgi = *global_illumination_pass_,
		.gpu_meshes = frame.gpuMeshes(),
		.mesh_instance_count = opaque_mesh_count_,
		.gpu_culling_available = gpu_mesh_culling_pass_ != nullptr,
		.use_gpu_culling = frame.use_gpu_culling,
		.has_translucent_draws = !frame.draws.translucent.empty(),
		.draw_translucency = frame.draw_translucency,
		.sorted_translucent = frame.draw_translucency && forward_translucency_pass_->scheduledGpuSort(),
		.isolated_actor = frame.rendering_isolated_actor,
		.shadow_visibility = frame.has_shadow ? &shadow_visibility : nullptr,
		.point_shadows = frame.point_shadows,
		.use_point_shadows = frame.use_point_shadows,
		.ambient_visibility = frame.ambient_visibility != default_white_texture_ ? frame.ambient_visibility : nullptr,
		.use_screen_ao = frame.use_screen_ao,
		.ao_nrd_active = ambient_occlusion_pass_->usedNrd(),
		.lighting_hdr = *scene_lighting_hdr_,
		.sky_irradiance = frame.diffuse_sky.texture,
		.sky_radiance = frame.sky_radiance,
		.software_gi_output = frame.software_gi_output,
		.hybrid_diffuse_active = frame.software_gi_output && software_gi_pass_->usedScreenTrace(),
		.reflection_hits = frame.ssr_ready ? &screen_space_reflections_pass_->getHitTexture() : nullptr,
		.software_specular = frame.software_specular,
		.reflection_output = frame.composite_reflections ? &scene_color_hdr : nullptr,
		.early_ssr_ready = frame.early_ssr_ready,
		.composite_ssr = frame.composite_ssr
	}, getPassResourcePreview(), output_target, output);
#endif
}


void DeferredRenderer::endFrame(const FrameContext& frame)
{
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
	if (frame.point_shadows.maps.front().texture && frame_fence != 0)
	{
		point_shadow_pass_->recordSubmission(frame_fence);
	}
	if (!frame.terrain_draws.meshes.empty() && frame_fence != 0)
	{
		terrain_last_use_ = frame_fence;
	}
	if (frame.foliage_instances.count != 0 && frame_fence != 0)
	{
		foliage_last_use_ = frame_fence;
	}
	if (frame.draw_translucency)
	{
		forward_translucency_pass_->recordSubmission(frame_fence);
	}
	if (frame.passes.deferred_lighting)
	{
		deferred_lighting_pass_->recordSubmission(frame_fence);
	}
	// Terrain and foliage draws belong to the frame, appended after the cached scene meshes.
	while (frame.draws.opaque.size() > opaque_mesh_count_)
	{
		frame.draws.opaque.pop_back();
	}
	previous_view_projection_ = frame.camera.getViewProjectionMatrix();
	if (frame.passes.gbuffer)
	{
		rendered_terrain_last_frame_ = frame.render_terrain_in_gbuffer;
		rendered_foliage_last_frame_ = frame.render_foliage_in_gbuffer;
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
			radeon_rays_scene_->tracer().setCompactionMode(render_settings_.passes.ray_compaction);
			radeon_rays_scene_->tracer().setSortingMode(render_settings_.passes.ray_sorting);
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
