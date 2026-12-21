#include "deferredrenderer.hpp"

#include "framecontext.hpp"
#include "frametargetresize.hpp"
#include "passes/geometry/forwardtranslucencypass.hpp"
#include "passes/geometry/geometry.hpp"
#include "passes/lighting/lighting.hpp"
#include "passes/postprocess/postprocesspass.hpp"

#include <engine/scene/scene.h>
#include <engine/scene/camera.h>
#include <engine/core/utility/assert.h>
#include <engine/core/utility/log.h>
#include <engine/core/utility/profiler.h>

#include "interface/renderdevice.h"
#include "interface/texture.h"

#include <optional>
#include <utility>


namespace render {

std::unique_ptr<DeferredRenderer> DeferredRenderer::create(IRenderDevice& render_device, const RenderSettings& render_settings)
{
	std::unique_ptr<DeferredRenderer> deferred_renderer(new DeferredRenderer(render_device, render_settings));
	if (!deferred_renderer->passes_.initialize(render_device, deferred_renderer->pipeline_state_manager_, render_settings))
	{
		return nullptr;
	}
#ifndef BOREAL_DEPLOY
	if (!deferred_renderer->editor_.initialize() ||
		!deferred_renderer->pass_map_.initialize(render_device, deferred_renderer->pipeline_state_manager_))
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


void DeferredRenderer::render(const scene::Scene& scene, const scene::Camera& scene_camera, ITexture& output_target, ERenderOutput output,
	float delta_seconds)
{
	PROFILE_CPU("Deferred renderer");
	render_device_.getResourceManager().deferredReleases().collect();
	PROFILE_GPU_TIMING_FRAME();

	const auto& passes = render_settings_.passes;
	auto view = render_view_.prepare(scene_camera, render_settings_);
	RenderSceneInputs inputs{
		.scene = scene,
		.previous_view_projection = view.previous_view_projection,
		.gbuffer = passes.geometry.gbuffer,
		.reset_motion = view.reset_motion,
	};
#ifndef BOREAL_DEPLOY
	editor_.applySceneInputs(inputs);
#endif
	const auto prepared = render_scene_->prepare(inputs);
	if (prepared.reset_motion)
	{
		passes_.invalidateMotionHistory();
	}
	view.applyJitter(passes_.postprocess->antiAliasing(), render_settings_.render_width, render_settings_.render_height);

	const FrameContext frame{
		.scene = scene,
		.view = view,
		.prepared = prepared,
		.settings = render_settings_,
		.resources = resources_,
		.depth_pyramids = passes_.depth_pyramids,
#ifndef BOREAL_DEPLOY
		.preview_sky = getPassResourcePreview() == EPassMapResource::kDiffuseSkyIrradiance,
		.trace_stats = ray_trace_stats_enabled_,
		.traversal_stats = bvh_traversal_stats_enabled_
#endif
	};
	const auto geometry = passes_.geometry->execute(frame);
#ifndef BOREAL_DEPLOY
	if (passes.geometry.gbuffer)
	{
		editor_.pickMesh(scene, prepared.draws.opaque, view.camera, geometry.lod_view, frame.gbuffer.depth);
	}
#endif
	const auto lighting = passes_.lighting->execute(frame, geometry.gpuMeshes());
#ifndef BOREAL_DEPLOY
	if (!lighting.plan.show_indirect && !lighting.plan.show_reflection_debug)
	{
		editor_.drawWorldGrid(view.camera, lighting.scene_color, frame.gbuffer.depth);
	}
#endif
	renderTranslucency(frame, geometry, lighting);
	renderPostprocess(frame, geometry, lighting, output_target, output, delta_seconds);
	endFrame(frame);
}


void DeferredRenderer::renderTranslucency(const FrameContext& frame, const GeometryFrame& geometry, const LightingResult& lighting)
{
	if (lighting.draw_translucency)
	{
		const auto* irradiance = frame.prepared.environment.diffuse_irradiance;
		const ForwardTranslucencyInputs inputs = {
			irradiance ? *irradiance : frame.resources.white(),
			irradiance ? frame.scene.getDiffuseIblIntensity() : 0.0f,
			frame.gbuffer.depth, lighting.scene_color,
			lighting.shadows.atlasOr(frame.resources.white()), lighting.shadows.sampling()
		};
		passes_.translucency->execute(frame.prepared.draws.translucent, frame.view.camera, frame.scene.getDirectionalLight(), inputs,
			frame.settings.passes.geometry.gpu_sorting ? geometry.gpuMeshes() : nullptr,
			frame.prepared.snapshot_version, frame.prepared.translucent_version);
	}
}


void DeferredRenderer::renderPostprocess(const FrameContext& frame, const GeometryFrame& geometry, const LightingResult& lighting,
	ITexture& output_target, ERenderOutput output, float delta_seconds)
{
	const EDebugRenderView postprocess_view = lighting.plan.show_reflection_sources ? EDebugRenderView::kLightingHDR : frame.settings.debug_view;
	const PostprocessInputs postprocess_inputs = {
		lighting.postprocess_color,
		frame.gbuffer.depth,
		frame.gbuffer.base_color,
		frame.gbuffer.normal,
		frame.gbuffer.material,
		lighting.ao.outputOr(frame.resources.white()),
		frame.gbuffer.motion,
		lighting.shadows.preview ? *lighting.shadows.preview : lighting.shadows.visibilityOr(frame.resources.white()),
		lighting.reflection_preview,
		frame.view.jitter_pixels,
		frame.view.camera.getNearPlane(),
		frame.view.camera.getFarPlane(),
		frame.settings.passes.isTaaActive(postprocess_view)
	};
	[[maybe_unused]] const auto result = passes_.postprocess->execute(
		postprocess_inputs, output_target, postprocess_view, frame.settings.passes.postprocess, output, delta_seconds);

#ifndef BOREAL_DEPLOY
	pass_map_.record({
		.context = frame,
		.geometry = geometry,
		.lighting = lighting,
		.inputs = postprocess_inputs,
		.postprocess = result,
		.gpu_culling_available = passes_.geometry->supportsGpuCulling(),
		.sorted_translucent = lighting.draw_translucency && passes_.translucency->scheduledGpuSort()
	}, getPassResourcePreview(), output_target, output);
#endif
}


void DeferredRenderer::endFrame(const FrameContext& frame)
{
	const FenceValue frame_fence = render_device_.executeCommandLists(ECommandListType::kDirect);
	if (frame_fence)
	{
		last_frame_fence_ = frame_fence;
	}
	passes_.recordSubmission(frame_fence);
	render_view_.endFrame(frame.view);
	render_scene_->endFrame(frame.prepared, frame.settings.passes.geometry.gbuffer, frame_fence);
	if (!frame.settings.passes.geometry.gbuffer)
	{
		passes_.invalidateMotionHistory();
	}
}


FenceValue DeferredRenderer::prepareSceneResources(const scene::Scene& scene)
{
	const FenceValue upload = render_scene_->prepareResources(scene);
	if (upload)
	{
		last_frame_fence_ = upload;
	}
	return upload;
}


std::shared_ptr<const scene::CpuAssetCache> DeferredRenderer::snapshotCpuAssets() const
{
	return render_scene_->snapshotCpuAssets();
}


bool DeferredRenderer::hasModelResources(const std::string& path) const
{
	return render_scene_->hasModelResources(path);
}


void DeferredRenderer::setAmbientOcclusion(EAmbientOcclusion implementation)
{
	if (render_settings_.ambient_occlusion != implementation &&
		passes_.lighting->setAmbientOcclusion(implementation, render_settings_.render_width, render_settings_.render_height))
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
	return render_settings_.passes.shadows.directional ? passes_.lighting->getDirectionalShadowVolumes() : std::span<const DirectionalShadowVolume>{};
}


std::optional<GpuMeshCullingStats> DeferredRenderer::getGpuMeshCullingStats() const
{
	return passes_.geometry->getCullingStats();
}


std::optional<PointLightCullingStats> DeferredRenderer::getPointLightCullingStats() const
{
	return render_settings_.passes.direct.enabled && render_settings_.passes.direct.tiled_point_lights
		? passes_.lighting->getPointLightCullingStats() : std::nullopt;
}

std::optional<RayTraceStats> DeferredRenderer::getRayTraceStats() const
{
	return passes_.lighting->getRayTraceStats();
}


ResourceCacheStats DeferredRenderer::getResourceCacheStats() const
{
	return render_scene_->getResourceCacheStats();
}


std::optional<BvhStats> DeferredRenderer::getBvhStats() const
{
	return passes_.lighting->getBvhStats();
}


ViewportPick DeferredRenderer::renderViewport(const scene::Scene& scene, const scene::Camera& camera, ITexture& output_target,
	const ViewportRenderSettings& settings, float delta_seconds)
{
	EditorRendering::Viewport viewport(editor_, settings, render_settings_.debug_view);
	if (viewport.reset_motion)
	{
		invalidateMotionHistory();
	}
	else if (viewport.reset_taa)
	{
		passes_.postprocess->antiAliasing().invalidateTaaHistory();
	}
	render(scene, camera, output_target, ERenderOutput::kTexture, delta_seconds);
	return std::move(viewport.pick);
}
#endif


DeferredRenderer::~DeferredRenderer()
{
	waitForLastFrame();
}


void DeferredRenderer::waitForLastFrame()
{
	if (last_frame_fence_ && !render_device_.isDirectQueueComplete(last_frame_fence_))
	{
		render_device_.waitForDirectQueue(last_frame_fence_);
	}
}


DeferredRenderer::DeferredRenderer(IRenderDevice& render_device, const RenderSettings& render_settings)
	: IRenderer(render_device, render_settings)
	, resources_(render_device.getResourceManager())
	, passes_(render_device)
#ifndef BOREAL_DEPLOY
	, editor_(render_device, pipeline_state_manager_)
#endif
{}


bool DeferredRenderer::resizeFrameTargets(uint32_t width, uint32_t height)
{
	// Publish shared and pass-local textures together, or keep the complete previous frame set.
	render_device_.getResourceManager().deferredReleases().collect();
	FrameTargetResize targets(render_device_.getResourceManager());
	resources_.stageResize(width, height, targets);
	passes_.resize(width, height, targets);
	return resources_.applyResize(targets);
}


}  // namespace render
