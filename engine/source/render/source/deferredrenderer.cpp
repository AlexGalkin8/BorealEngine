#include "deferredrenderer.hpp"
#include "lightingplan.hpp"

#include "rendermeshcache.hpp"
#include "modeluploadtimings.hpp"
#include "deferredrenderformats.hpp"

#include "frametargetresize.hpp"
#include "pipelinestatemanager.hpp"
#include "environmentlightingcache.hpp"
#include "passes/lighting/ambientocclusion/ambientocclusion.hpp"
#include "passes/lighting/diffuse/indirectdiffuse.hpp"
#include "passes/lighting/direct/directlighting.hpp"
#include "passes/lighting/shadows/shadows.hpp"
#include "passes/lighting/specular/indirectspecular.hpp"
#include "passes/lighting/direct/deferredlightingpass.hpp"
#include "passes/forwardtranslucencypass.hpp"
#include "passes/depthprepass.hpp"
#include "passes/gbufferpass.hpp"
#include "passes/gpumeshcullingpass.hpp"
#include "passes/skypass.hpp"
#include "passes/postprocess/postprocesspass.hpp"
#include "raytracing/raytracingscene.hpp"
#include "passes/screenspacedepthpyramid.hpp"

#include "interface/raytracing.h"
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
	if (!deferred_renderer->passes_.initialize(render_device, deferred_renderer->pipeline_state_manager_, render_settings))
	{
		return nullptr;
	}
#ifndef BOREAL_DEPLOY
	if (!deferred_renderer->pass_map_.initialize(render_device, deferred_renderer->pipeline_state_manager_))
	{
		return nullptr;
	}
#endif

	if (!deferred_renderer->resizeFrameTargets(render_settings.render_width, render_settings.render_height))
	{
		LOG_ERROR("DeferredRenderer", "Failed to allocate initial textures for {}x{}.", render_settings.render_width, render_settings.render_height);
		return nullptr;
	}
	deferred_renderer->invalidateMotionHistory();
	GpuResourceManager& resource_manager = render_device.getResourceManager();
	deferred_renderer->render_mesh_cache_ = std::make_unique<RenderMeshCache>(render_device, deferred_renderer->resources_.white());
	deferred_renderer->environment_lighting_cache_ = std::make_unique<EnvironmentLightingCache>(resource_manager);

	return deferred_renderer;
}

// Lives on the render stack. The culling result must outlive geometry, shadows and translucent draws.
struct DeferredRenderer::FrameContext
{
	const scene::Scene& scene;
	scene::Camera camera;
	const RenderPassSettings& passes;
	GBufferTargets gbuffer;
	ITexture& lighting;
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
	IndirectDiffuseFrame diffuse{ camera, passes, plan, motion_frame };
	IndirectSpecularFrame specular{ camera, passes, plan, paths, lighting };

	ShadowFrame shadows{};
	bool draw_translucency = false;

	const ITexture* screen_depth_pyramid = nullptr;
	AmbientOcclusionFrame ao{};
	const ITexture* sky_radiance = nullptr;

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

	FrameContext frame{ scene, scene_camera, render_settings_.passes, resources_.getGBuffer(), resources_.lighting(),
		scene_mesh_draws_, { previous_view_projection_, 0, 0 } };
	beginFrame(frame);
	prepareScene(frame);
	renderGeometry(frame);
	prepareLighting(frame);
	renderShadows(frame);

	const SoftwareGiReceivers receivers = prepareLightingInputs(frame);
	renderDeferredLighting(frame);
	passes_.indirect_diffuse->resolve(frame.diffuse, frame.paths, receivers, passes_.lighting->getSsgiSourceLighting(),
		frame.lighting, render_settings_.lighting_model);
	renderSky(frame);
	ITexture& scene_color = renderReflections(frame, receivers);
	renderTranslucency(frame, scene_color);
	renderPostprocess(frame, scene_color, output_target, output, delta_seconds);
	endFrame(frame);
}


void DeferredRenderer::beginFrame(const FrameContext& frame)
{
	if (passes_.ray_scene)
	{
		passes_.ray_scene->configure(frame.passes.ray_tracing);
	}
#ifndef BOREAL_DEPLOY
	++ray_trace_frame_;
	if (passes_.ray_scene)
	{
		passes_.ray_scene->tracer().beginStats(ray_trace_stats_enabled_, ray_trace_frame_, bvh_traversal_stats_enabled_);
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
	frame.render_terrain_in_gbuffer = frame.passes.geometry.gbuffer && !frame.terrain_draws.meshes.empty();
	frame.render_foliage_in_gbuffer = frame.passes.geometry.gbuffer && frame.foliage_instances.count != 0;
	const bool use_jitter = frame.passes.postprocess.anti_aliasing.taa_jitter && frame.passes.isTaaActive(render_settings_.debug_view);
	if (use_jitter != used_taa_jitter_ || frame.render_terrain_in_gbuffer != rendered_terrain_last_frame_ || frame.terrain_draws.changed ||
		frame.render_foliage_in_gbuffer != rendered_foliage_last_frame_ || frame.foliage_instances.changed)
	{
		invalidateMotionHistory();
		used_taa_jitter_ = use_jitter;
	}

	frame.jitter_pixels = use_jitter ? passes_.postprocess->antiAliasing().getTaaJitterPixels() : math::Vector2{};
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
	const float projection_scale_x = std::abs(projection.m00) * static_cast<float>(frame.gbuffer.depth.getWidth());
	const float projection_scale_y = std::abs(projection.m11) * static_cast<float>(frame.gbuffer.depth.getHeight());
	const auto& geometry = frame.passes.geometry;
	// CPU and GPU LOD selection compare projected error against a unit threshold.
	const float lod_scale = 0.5f * std::max(projection_scale_x, projection_scale_y) / std::clamp(geometry.lod_error_pixels, 1.0f, 4.0f);
	const MeshLodView lod_view{ { view.m20, view.m21, view.m22, view.m23 }, lod_scale, frame.camera.getNearPlane() };

	const std::span<const StaticMeshDraw> opaque = frame.draws.opaque;
	frame.use_gpu_culling = passes_.mesh_culling && geometry.gpu_mesh_culling &&
		(geometry.depth_prepass || geometry.gbuffer || (geometry.forward_translucency && !frame.draws.translucent.empty()));
#ifndef BOREAL_DEPLOY
	if (passes_.mesh_culling && !frame.use_gpu_culling)
	{
		passes_.mesh_culling->resetStats();
	}
#endif
	const GpuMeshDrawSettings draw_settings{
		.sort_depth = geometry.gpu_sorting && (geometry.depth_prepass || geometry.gbuffer),
		.batch_depth = geometry.depth_prepass,
		.batch_gbuffer = geometry.gbuffer && passes_.gbuffer->supportsBatching(),
	};
	if (frame.use_gpu_culling)
	{
		const auto result = passes_.mesh_culling->execute(opaque.first(opaque_mesh_count_), frame.draws.translucent,
			view_projection, lod_view, frame.motion_frame, mesh_snapshot_version_, mesh_instance_version_, mesh_transform_updates_,
			draw_settings, resources_.white());
		if (result)
		{
			frame.culling.emplace(*result);
		}
	}
	const std::span<const StaticMeshDraw> camera_draws = frame.gpuMeshes() ? opaque.subspan(opaque_mesh_count_) : opaque;
	if (geometry.depth_prepass)
	{
		passes_.depth->execute(frame.gbuffer.depth, camera_draws, view_projection, frame.gpuMeshes(), lod_view);
	}
	if (frame.gpuMeshes() && geometry.depth_prepass && geometry.gbuffer && geometry.gpu_occlusion_culling)
	{
		auto* pyramid = passes_.getDepthPyramid(render_device_, true);
		const ITexture* hierarchy = pyramid ? pyramid->execute(frame.gbuffer.depth, "GPU occlusion depth hierarchy") : nullptr;
		if (hierarchy)
		{
			const auto filtered = passes_.mesh_culling->execute(opaque.first(opaque_mesh_count_), frame.draws.translucent,
				view_projection, lod_view, frame.motion_frame, mesh_snapshot_version_, mesh_instance_version_, mesh_transform_updates_,
				draw_settings, resources_.white(), hierarchy);
			if (filtered)
			{
				frame.culling.emplace(*filtered);
			}
		}
	}
	passes_.gbuffer->execute(frame.gbuffer, camera_draws, frame.terrain_draws, view_projection, frame.gpuMeshes(), frame.motion_frame,
		lod_view, geometry);
#ifndef BOREAL_DEPLOY
	if (pick_x_ != UINT32_MAX && geometry.gbuffer)
	{
		pickMesh(frame.scene, frame.draws.opaque, view_projection, lod_view);
	}
#endif
}


void DeferredRenderer::prepareLighting(FrameContext& frame)
{
	auto& diffuse = frame.diffuse;
	diffuse.draws = std::span(frame.draws.opaque).first(opaque_mesh_count_);
	diffuse.geometry_version = ray_geometry_version_;
	diffuse.mesh_snapshot = mesh_snapshot_version_;
	diffuse.setLights(frame.scene, frame.environment.radiance);
	frame.paths = passes_.indirect_diffuse->prepare(diffuse, diffuse.needsSoftwareScene() ? getRayTracingScene() : nullptr, resources_.white());
}


void DeferredRenderer::renderShadows(FrameContext& frame)
{
	// Reflection previews sample opaque lighting. Other views may need to keep shadows for translucent receivers.
	frame.draw_translucency = frame.passes.geometry.forward_translucency && !frame.plan.show_reflection_color && !frame.plan.show_reflection_debug &&
		!frame.plan.isolate_lighting && !frame.draws.translucent.empty();
	frame.shadows = passes_.shadows->execute({
		frame.scene, frame.camera, frame.gbuffer.depth, frame.gbuffer.normal, frame.draws.opaque,
		opaque_mesh_count_, mesh_instance_version_, frame.gpuMeshes(),
		frame.draw_translucency ? static_cast<uint32_t>(frame.draws.translucent.size()) : 0u
	}, frame.passes, frame.plan.view);
}


SoftwareGiReceivers DeferredRenderer::prepareLightingInputs(FrameContext& frame)
{
	if (frame.paths.ssgi_hierarchy || frame.paths.ssr_hierarchy)
	{
		if (auto* pyramid = passes_.getDepthPyramid(render_device_, false))
		{
			const char* name = frame.paths.ssgi_hierarchy ? (frame.paths.hybrid_diffuse ? "Indirect Diffuse/Depth hierarchy" : "SSGI depth hierarchy")
				: "SSR depth hierarchy";
			frame.screen_depth_pyramid = pyramid->execute(frame.gbuffer.depth, name);
		}
	}

	SoftwareGiReceivers gi_receivers{
		frame.gbuffer.depth, frame.gbuffer.normal, frame.gbuffer.base_color, frame.gbuffer.material,
		frame.gbuffer.emissive, frame.gbuffer.specular, frame.gbuffer.motion,
		&frame.gbuffer.geometric_normal, &passes_.lighting->getSpecularResponse(),
		frame.passes.ray_tracing.sun_csm ? frame.shadows.sun : nullptr,
	};
	gi_receivers.diffuse_screen_source = frame.paths.hybrid_diffuse ? &passes_.lighting->getSsgiSourceLighting() : nullptr;
	gi_receivers.depth_pyramid = frame.paths.ssgi_hierarchy ? frame.screen_depth_pyramid : nullptr;
	passes_.indirect_specular->preparePrimary(frame.specular, gi_receivers, frame.screen_depth_pyramid);
	passes_.indirect_diffuse->preparePrimary(frame.diffuse, frame.paths, gi_receivers,
		frame.paths.trace_sky_irradiance ? getRayTracingScene() : nullptr);
	frame.ao = passes_.ao->execute(frame.camera, { frame.gbuffer.depth, frame.gbuffer.normal, frame.gbuffer.material, frame.gbuffer.motion },
		frame.passes, frame.plan.view, frame.paths.use_diffuse_ibl, frame.diffuse.sky_result.texture);
	return gi_receivers;
}


void DeferredRenderer::renderDeferredLighting(const FrameContext& frame)
{
	if (frame.passes.direct.enabled && !frame.plan.show_gi_sky)
	{
		const auto direct = passes_.direct_lighting->prepare(frame.scene.getDirectionalLight(), frame.scene.getPointLights(),
			frame.shadows.points.maps, frame.camera, frame.lighting.getWidth(), frame.lighting.getHeight(),
			frame.passes, render_settings_.lighting_model, frame.plan.view == EDebugRenderView::kDiffuseIblOnly);
		const DeferredLightingInputs lighting_inputs = {
			frame.gbuffer.depth, frame.gbuffer.base_color,
			frame.gbuffer.normal, frame.gbuffer.material, frame.gbuffer.geometric_normal, frame.gbuffer.emissive, frame.gbuffer.specular,
			frame.ao.outputOr(resources_.white()),
			frame.shadows.visibilityOr(resources_.white()),
			resources_.white(),
			resources_.blackCube(),
			frame.environment.diffuse_irradiance,
			frame.diffuse.sky_result.texture,
			frame.environment.specular_radiance,
			frame.specular_brdf_lut,
			direct, frame.scene.getDiffuseIblIntensity(),
		};

		passes_.lighting->execute(
			frame.camera, lighting_inputs,
			frame.lighting, frame.passes, frame.paths.output_reflection_inputs, frame.paths.output_ssgi_source, frame.plan.view);
	}
	else
	{
		ITexture& lighting = frame.lighting;
		ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, "Clear Scene Lighting");
		commands.transitionTexture(lighting, EResourceState::kShaderResource, EResourceState::kRenderTarget);
		commands.clearRenderTarget(lighting, 0.0f, 0.0f, 0.0f, 0.0f);
		commands.transitionTexture(lighting, EResourceState::kRenderTarget, EResourceState::kShaderResource);
		render_device_.submitCommandList(commands);
	}
}


void DeferredRenderer::renderSky(FrameContext& frame)
{
	const scene::DirectionalLight& sun = frame.scene.getDirectionalLight();
	const bool show_sun_disk = frame.scene.showsSunDisk() && frame.scene.hasDirectionalLight() && sun.enabled &&
		sun.intensity > 0.0f && sun.direction_to_light.lengthSq() > 0.0f;
	frame.sky_radiance = frame.environment.radiance ? frame.environment.radiance : (show_sun_disk ? &resources_.black() : nullptr);
	if (frame.passes.geometry.sky && !frame.plan.isolate_lighting && frame.sky_radiance)
	{
		passes_.sky->execute(frame.camera, frame.gbuffer.depth, frame.lighting, *frame.sky_radiance, show_sun_disk ? &sun : nullptr);
	}
}


ITexture& DeferredRenderer::renderReflections(FrameContext& frame, const SoftwareGiReceivers& gi_receivers)
{
	const SpecularTraceInputs trace{
		passes_.indirect_diffuse->sharedSoftwarePass(), frame.diffuse.lights, frame.diffuse.environment, frame.diffuse.paired.specular
	};
	const ITexture& reflection_ibl = frame.paths.output_reflection_inputs ? passes_.lighting->getSpecularIbl() : resources_.black();
	ITexture& scene_color_hdr = passes_.indirect_specular->resolve(frame.specular, gi_receivers, trace,
		reflection_ibl, passes_.lighting->getSpecularResponse());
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
			frame.environment.diffuse_irradiance ? *frame.environment.diffuse_irradiance : resources_.white(),
			frame.environment.diffuse_irradiance ? frame.scene.getDiffuseIblIntensity() : 0.0f,
			frame.gbuffer.depth, scene_color_hdr,
			frame.shadows.atlasOr(resources_.white()), frame.shadows.sampling()
		};
		passes_.translucency->execute(frame.draws.translucent, frame.camera, frame.scene.getDirectionalLight(), inputs,
			frame.passes.geometry.gpu_sorting ? frame.gpuMeshes() : nullptr, mesh_snapshot_version_, translucent_version_);
	}
}


void DeferredRenderer::renderPostprocess(const FrameContext& frame, ITexture& scene_color_hdr, ITexture& output_target,
	ERenderOutput output, float delta_seconds)
{
	const EDebugRenderView postprocess_view = frame.plan.show_reflection_sources ? EDebugRenderView::kLightingHDR : render_settings_.debug_view;
	const PostprocessInputs postprocess_inputs = {
		frame.plan.show_indirect ? passes_.indirect_diffuse->debugOutput(frame.diffuse, frame.lighting) : scene_color_hdr,
		frame.gbuffer.depth,
		frame.gbuffer.base_color,
		frame.gbuffer.normal,
		frame.gbuffer.material,
		frame.ao.outputOr(resources_.white()),
		frame.gbuffer.motion,
		frame.shadows.preview ? *frame.shadows.preview : frame.shadows.visibilityOr(resources_.white()),
		frame.plan.show_reflections && frame.specular.hits ? *frame.specular.hits : frame.lighting,
		frame.jitter_pixels,
		frame.camera.getNearPlane(),
		frame.camera.getFarPlane(),
		frame.passes.isTaaActive(postprocess_view)
	};
	[[maybe_unused]] const auto result = passes_.postprocess->execute(
		postprocess_inputs, output_target, postprocess_view, frame.passes.postprocess, output, delta_seconds);

#ifndef BOREAL_DEPLOY
	pass_map_.record({
		.settings = render_settings_,
		.plan = frame.plan,
		.paths = frame.paths,
		.inputs = postprocess_inputs,
		.postprocess = result,
		.direct_lighting = *passes_.direct_lighting,
		.lighting = *passes_.lighting,
		.indirect_diffuse = *passes_.indirect_diffuse,
		.gpu_meshes = frame.gpuMeshes(),
		.mesh_instance_count = opaque_mesh_count_,
		.gpu_culling_available = passes_.mesh_culling != nullptr,
		.use_gpu_culling = frame.use_gpu_culling,
		.has_translucent_draws = !frame.draws.translucent.empty(),
		.draw_translucency = frame.draw_translucency,
		.sorted_translucent = frame.draw_translucency && passes_.translucency->scheduledGpuSort(),
		.isolated_actor = frame.rendering_isolated_actor,
		.shadows = frame.shadows,
		.ao = frame.ao,
		.lighting_hdr = frame.lighting,
		.sky_irradiance = frame.diffuse.sky_result.texture,
		.sky_radiance = frame.sky_radiance,
		.software_gi_output = frame.diffuse.software_output,
		.hybrid_diffuse_active = frame.diffuse.software_output && passes_.indirect_diffuse->usedScreenTrace(),
		.specular = frame.specular
	}, getPassResourcePreview(), output_target, output);
#endif
}


void DeferredRenderer::endFrame(const FrameContext& frame)
{
#ifndef BOREAL_DEPLOY
	if (passes_.ray_scene)
	{
		passes_.ray_scene->tracer().finishStats();
	}
#endif
	const FenceValue frame_fence = render_device_.executeCommandLists(ECommandListType::kDirect);
	passes_.recordSubmission(frame_fence);
	if (!frame.terrain_draws.meshes.empty() && frame_fence != 0)
	{
		terrain_last_use_ = frame_fence;
	}
	if (frame.foliage_instances.count != 0 && frame_fence != 0)
	{
		foliage_last_use_ = frame_fence;
	}
	// Terrain and foliage draws belong to the frame, appended after the cached scene meshes.
	while (frame.draws.opaque.size() > opaque_mesh_count_)
	{
		frame.draws.opaque.pop_back();
	}
	previous_view_projection_ = frame.camera.getViewProjectionMatrix();
	if (frame.passes.geometry.gbuffer)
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
	if (render_settings_.ambient_occlusion != implementation &&
		passes_.ao->setImplementation(implementation, render_settings_.render_width, render_settings_.render_height))
	{
		render_settings_.ambient_occlusion = implementation;
	}
}


void DeferredRenderer::setTaaImplementation(ETaaImplementation implementation)
{
	if (implementation != render_settings_.taa_implementation)
	{
		if (passes_.postprocess->antiAliasing().setTaaImplementation(pipeline_state_manager_, implementation,
			render_settings_.render_width, render_settings_.render_height))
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
	passes_.invalidateMotionHistory();
}


void DeferredRenderer::invalidateExposureHistory()
{
	passes_.postprocess->invalidateExposureHistory();
}


void DeferredRenderer::resize(uint32_t width, uint32_t height)
{
	ASSERT_MSG_RETURN_VOID(width > 0 && height > 0, "Renderer resize requires a nonzero output size");

	if (render_settings_.render_width == width && render_settings_.render_height == height)
	{
		return;
	}

	if (!resizeFrameTargets(width, height))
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
	return render_settings_.passes.shadows.directional ? passes_.shadows->getVolumes() : std::span<const DirectionalShadowVolume>{};
}


std::optional<GpuMeshCullingStats> DeferredRenderer::getGpuMeshCullingStats() const
{
	return passes_.mesh_culling ? passes_.mesh_culling->getStats() : std::nullopt;
}


std::optional<PointLightCullingStats> DeferredRenderer::getPointLightCullingStats() const
{
	return render_settings_.passes.direct.enabled && render_settings_.passes.direct.tiled_point_lights
		? passes_.direct_lighting->getPointLightCullingStats() : std::nullopt;
}

std::optional<RayTraceStats> DeferredRenderer::getRayTraceStats() const
{
	return passes_.ray_scene ? passes_.ray_scene->tracer().getStats() : std::nullopt;
}


std::optional<BvhStats> DeferredRenderer::getBvhStats() const
{
	return passes_.ray_scene ? passes_.ray_scene->getBvhStats() : std::nullopt;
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
		passes_.postprocess->antiAliasing().invalidateTaaHistory();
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


RayTracingScene* DeferredRenderer::getRayTracingScene()
{
	if (!ray_scene_initialized_)
	{
		passes_.ray_scene = RayTracingScene::create(render_device_);
		ray_scene_initialized_ = true;
		if (passes_.ray_scene)
		{
			passes_.ray_scene->configure(render_settings_.passes.ray_tracing);
		}
#ifndef BOREAL_DEPLOY
		if (passes_.ray_scene)
		{
			passes_.ray_scene->tracer().beginStats(ray_trace_stats_enabled_, ray_trace_frame_, bvh_traversal_stats_enabled_);
		}
#endif
	}
	return passes_.ray_scene.get();
}


DeferredRenderer::~DeferredRenderer()
{}


DeferredRenderer::DeferredRenderer(IRenderDevice& render_device, const RenderSettings& render_settings)
	: IRenderer(render_device, render_settings)
	, resources_(render_device.getResourceManager())
{}


bool DeferredRenderer::resizeFrameTargets(uint32_t width, uint32_t height)
{
	// Publish shared and pass-local textures together, or keep the complete previous frame set.
	FrameTargetResize targets(render_device_.getResourceManager());
	resources_.stageResize(width, height, targets);
	passes_.resize(width, height, targets);
	return resources_.applyResize(targets);
}



#ifndef BOREAL_DEPLOY
void DeferredRenderer::pickMesh(const scene::Scene& scene, const StaticMeshDrawList& draws, const math::Matrix4x4& view_projection,
	const MeshLodView& lod_view)
{
	ITexture& depth = resources_.depth();
	if (draws.empty() || pick_x_ >= depth.getWidth() || pick_y_ >= depth.getHeight())
	{
		return;
	}
	ASSERT_MSG_RETURN_VOID(draws.size() < (1u << 24), "Too many draws for exact float picking IDs");

	ITexture* picking_target = resources_.getOrCreatePickingTarget();
	ASSERT_MSG_RETURN_VOID(picking_target, "Failed to allocate the object ID target");
	ITexture& target = *picking_target;
	ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, "Viewport object IDs");
	commands.transitionTexture(target, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	commands.setRenderTarget(target, &depth);
	commands.clearRenderTarget(target, 0.0f, 0.0f, 0.0f, 0.0f);
	commands.setFullscreenViewport(target);
	const int32_t x = static_cast<int32_t>(pick_x_);
	const int32_t y = static_cast<int32_t>(pick_y_);
	commands.setScissorRect(x, y, x + 1, y + 1);
	drawStaticMeshIds(commands, draws, view_projection, passes_.picking, lod_view);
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
	commands.setRenderTarget(scene_color, &resources_.depth());
	commands.setFullscreenViewport(scene_color);
	commands.setPipelineState(*world_grid_pipeline_);
	commands.setGraphicsRoot32BitConstants(0, kConstantCount, &constants);
	commands.draw(6, 0);
	commands.transitionTexture(scene_color, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	render_device_.submitCommandList(commands);
}
#endif


}  // namespace render
