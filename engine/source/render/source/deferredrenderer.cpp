#include "deferredrenderer.hpp"
#include "lightingplan.hpp"

#include "renderscene.hpp"
#include "deferredrenderformats.hpp"

#include "frametargetresize.hpp"
#include "pipelinestatemanager.hpp"
#include "passes/lighting/ambientocclusion/ambientocclusion.hpp"
#include "passes/lighting/diffuse/indirectdiffuse.hpp"
#include "passes/lighting/direct/directlighting.hpp"
#include "passes/lighting/shadows/shadows.hpp"
#include "passes/lighting/specular/indirectspecular.hpp"
#include "passes/lighting/direct/deferredlightingpass.hpp"
#include "passes/geometry/forwardtranslucencypass.hpp"
#include "passes/geometry/geometry.hpp"
#include "passes/skypass.hpp"
#include "passes/postprocess/postprocesspass.hpp"
#include "raytracing/raytracingscene.hpp"

#include "interface/raytracing.h"
#include "interface/gpuresourcemanager.h"

#include <engine/scene/scene.h>
#include <engine/scene/camera.h>
#include <engine/core/utility/assert.h>
#include <engine/core/utility/log.h>
#include <engine/core/utility/profiler.h>

#include "interface/pipelinestate.hpp"
#include "interface/renderdevice.h"
#include "interface/commandlist.h"
#include "interface/texture.h"
#include "interface/buffer.h"

#include <algorithm>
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
	deferred_renderer->render_scene_ = std::make_unique<RenderScene>(render_device, deferred_renderer->resources_.white());
	deferred_renderer->invalidateMotionHistory();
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
	RenderSceneFrame prepared;
	math::Vector2 jitter_pixels{};
	GeometryFrame geometry{};

	LightingPlan plan{};
	LightingPaths paths{};
	IndirectDiffuseFrame diffuse{ camera, passes, plan, prepared.motion };
	IndirectSpecularFrame specular{ camera, passes, plan, paths, lighting };

	ShadowFrame shadows{};
	bool draw_translucency = false;

	AmbientOcclusionFrame ao{};
	const ITexture* sky_radiance = nullptr;
};


void DeferredRenderer::render(const scene::Scene& scene, const scene::Camera& scene_camera, ITexture& output_target, ERenderOutput output,
	float delta_seconds)
{
	PROFILE_CPU("Deferred renderer");
	PROFILE_GPU_TIMING_FRAME();

	beginFrame();
	const auto& passes = render_settings_.passes;
	const bool use_jitter = passes.postprocess.anti_aliasing.taa_jitter && passes.isTaaActive(render_settings_.debug_view);
	const RenderSceneInputs inputs{
		.scene = scene,
		.gbuffer = passes.geometry.gbuffer,
		.reset_motion = use_jitter != used_taa_jitter_,
#ifndef BOREAL_DEPLOY
		.isolated_actor = isolated_actor_.lock(),
		.isolated_node = isolated_node_,
		.placement_preview = placement_preview_,
#endif
	};
	FrameContext frame{ scene, scene_camera, passes, resources_.getGBuffer(), resources_.lighting(), render_scene_->prepare(inputs) };
	prepareView(frame, use_jitter);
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


void DeferredRenderer::beginFrame()
{
	if (passes_.ray_scene)
	{
		passes_.ray_scene->configure(render_settings_.passes.ray_tracing);
	}
#ifndef BOREAL_DEPLOY
	++ray_trace_frame_;
	if (passes_.ray_scene)
	{
		passes_.ray_scene->tracer().beginStats(ray_trace_stats_enabled_, ray_trace_frame_, bvh_traversal_stats_enabled_);
	}
#endif
}


void DeferredRenderer::prepareView(FrameContext& frame, bool use_jitter)
{
	if (frame.prepared.reset_motion)
	{
		passes_.invalidateMotionHistory();
	}
	used_taa_jitter_ = use_jitter;
	frame.jitter_pixels = use_jitter ? passes_.postprocess->antiAliasing().getTaaJitterPixels() : math::Vector2{};
	if (use_jitter)
	{
		frame.camera.setProjectionJitter({
			2.0f * frame.jitter_pixels.x / static_cast<float>(render_settings_.render_width),
			-2.0f * frame.jitter_pixels.y / static_cast<float>(render_settings_.render_height)
			});
	}

	bool preview_sky = false;
#ifndef BOREAL_DEPLOY
	preview_sky = getPassResourcePreview() == EPassMapResource::kDiffuseSkyIrradiance;
#endif
	frame.plan = planLighting(frame.passes, render_settings_.debug_view, render_settings_.lighting_model, {
		frame.prepared.isolated, frame.prepared.specular_brdf_lut != nullptr, frame.prepared.environment.radiance != nullptr,
		frame.prepared.environment.diffuse_irradiance != nullptr, frame.scene.getDiffuseIblIntensity(), preview_sky
	});
}


void DeferredRenderer::renderGeometry(FrameContext& frame)
{
	passes_.geometry->execute({
		.camera = frame.camera,
		.settings = frame.passes.geometry,
		.gbuffer = frame.gbuffer,
		.draws = frame.prepared.draws,
		.terrain = frame.prepared.terrain,
		.motion = frame.prepared.motion,
		.fallback_depth = resources_.white(),
		.depth_pyramids = passes_.depth_pyramids,
		.opaque_mesh_count = frame.prepared.opaque_mesh_count,
		.snapshot_version = frame.prepared.snapshot_version,
		.instance_version = frame.prepared.instance_version,
		.transform_updates = frame.prepared.transform_updates
	}, frame.geometry);
#ifndef BOREAL_DEPLOY
	if (pick_x_ != UINT32_MAX && frame.passes.geometry.gbuffer)
	{
		pickMesh(frame.scene, frame.prepared.draws.opaque, frame.camera.getViewProjectionMatrix(), frame.geometry.lod_view);
	}
#endif
}


void DeferredRenderer::prepareLighting(FrameContext& frame)
{
	auto& diffuse = frame.diffuse;
	diffuse.draws = std::span(frame.prepared.draws.opaque).first(frame.prepared.opaque_mesh_count);
	diffuse.geometry_version = frame.prepared.ray_geometry_version;
	diffuse.mesh_snapshot = frame.prepared.snapshot_version;
	diffuse.setLights(frame.scene, frame.prepared.environment.radiance);
	frame.paths = passes_.indirect_diffuse->prepare(diffuse, diffuse.needsSoftwareScene() ? getRayTracingScene() : nullptr, resources_.white());
}


void DeferredRenderer::renderShadows(FrameContext& frame)
{
	// Reflection previews sample opaque lighting. Other views may need to keep shadows for translucent receivers.
	frame.draw_translucency = frame.passes.geometry.forward_translucency && !frame.plan.show_reflection_color && !frame.plan.show_reflection_debug &&
		!frame.plan.isolate_lighting && !frame.prepared.draws.translucent.empty();
	frame.shadows = passes_.shadows->execute({
		frame.scene, frame.camera, frame.gbuffer.depth, frame.gbuffer.normal, frame.prepared.draws.opaque,
		frame.prepared.opaque_mesh_count, frame.prepared.instance_version, frame.geometry.gpuMeshes(),
		frame.draw_translucency ? static_cast<uint32_t>(frame.prepared.draws.translucent.size()) : 0u
	}, frame.passes, frame.plan.view);
}


SoftwareGiReceivers DeferredRenderer::prepareLightingInputs(FrameContext& frame)
{
	const auto depth = passes_.depth_pyramids.buildScreenSpace(frame.gbuffer.depth, frame.paths);
	SoftwareGiReceivers gi_receivers{
		frame.gbuffer.depth, frame.gbuffer.normal, frame.gbuffer.base_color, frame.gbuffer.material,
		frame.gbuffer.emissive, frame.gbuffer.specular, frame.gbuffer.motion,
		&frame.gbuffer.geometric_normal, &passes_.lighting->getSpecularResponse(),
		frame.passes.ray_tracing.sun_csm ? frame.shadows.sun : nullptr,
	};
	gi_receivers.diffuse_screen_source = frame.paths.hybrid_diffuse ? &passes_.lighting->getSsgiSourceLighting() : nullptr;
	gi_receivers.depth_pyramid = depth.ssgi;
	passes_.indirect_specular->preparePrimary(frame.specular, gi_receivers, depth.ssr);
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
			frame.prepared.environment.diffuse_irradiance,
			frame.diffuse.sky_result.texture,
			frame.prepared.environment.specular_radiance,
			frame.prepared.specular_brdf_lut,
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
	frame.sky_radiance = frame.prepared.environment.radiance ? frame.prepared.environment.radiance : (show_sun_disk ? &resources_.black() : nullptr);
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
			frame.prepared.environment.diffuse_irradiance ? *frame.prepared.environment.diffuse_irradiance : resources_.white(),
			frame.prepared.environment.diffuse_irradiance ? frame.scene.getDiffuseIblIntensity() : 0.0f,
			frame.gbuffer.depth, scene_color_hdr,
			frame.shadows.atlasOr(resources_.white()), frame.shadows.sampling()
		};
		passes_.translucency->execute(frame.prepared.draws.translucent, frame.camera, frame.scene.getDirectionalLight(), inputs,
			frame.passes.geometry.gpu_sorting ? frame.geometry.gpuMeshes() : nullptr, frame.prepared.snapshot_version, frame.prepared.translucent_version);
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
		.gpu_meshes = frame.geometry.gpuMeshes(),
		.mesh_instance_count = frame.prepared.opaque_mesh_count,
		.gpu_culling_available = passes_.geometry->supportsGpuCulling(),
		.use_gpu_culling = frame.geometry.use_gpu_culling,
		.has_translucent_draws = !frame.prepared.draws.translucent.empty(),
		.draw_translucency = frame.draw_translucency,
		.sorted_translucent = frame.draw_translucency && passes_.translucency->scheduledGpuSort(),
		.isolated_actor = frame.prepared.isolated,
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
	render_scene_->endFrame(frame.prepared, frame.camera.getViewProjectionMatrix(), frame.passes.geometry.gbuffer, frame_fence);
	if (!frame.passes.geometry.gbuffer)
	{
		passes_.invalidateMotionHistory();
	}
}


FenceValue DeferredRenderer::prepareSceneResources(const scene::Scene& scene)
{
	return render_scene_->prepareResources(scene);
}


bool DeferredRenderer::hasModelResources(const std::string& path) const
{
	return render_scene_->hasModelResources(path);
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
	render_scene_->invalidateMotionHistory();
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
	return passes_.geometry->getCullingStats();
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
	, passes_(render_device)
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
