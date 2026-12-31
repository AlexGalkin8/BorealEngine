#include "deferredrenderer.hpp"

#include "framecontext.hpp"
#include "rendergraph/framegraph.hpp"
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
	float delta_seconds, const FrameExecutor& execute)
{
	PROFILE_CPU("Deferred renderer");
	beginFrame();
	const bool use_taa = passes_.postprocess->antiAliasing().prepareTaa(render_settings_);
	auto view = render_view_.prepare(scene_camera, render_settings_, use_taa);
	const auto prepared = render_scene_->prepare(sceneInputs(scene, view));
	if (render_device_.hasSubmissionFailure()) return;
	const auto frame = prepareFrame(view, prepared);

	// All scene access ends here. The executor joins before the render caches can be reused.
	const auto record = [this, &frame, &output_target, output, delta_seconds, frame_id = core::FrameDiagnostics::currentOrNext()]
	{
		const core::FrameDiagnostics diagnostics(frame_id);
		submitFrame(frame, output_target, output, delta_seconds);
	};
	if (execute) execute(record);
	else record();
}


void DeferredRenderer::submitFrame(const FrameContext& frame, ITexture& output_target, ERenderOutput output, float delta_seconds)
{
	PROFILE_GPU_TIMING_FRAME();
#ifdef BOREAL_DEPLOY
	FrameRecording recording(transient_pool_);
#else
	pass_map_.graph.frame_id = core::FrameDiagnostics::current();
	pass_map_.graph.settings = frame.settings;
#ifdef BOREAL_PROFILING
	pass_map_.graph.gpu = core::GpuTimingFrameScope::getCurrent();
#endif
	FrameRecording recording(transient_pool_, &pass_map_.graph.recording);
#endif

	const auto& passes = frame.settings.passes;
	const auto view = frame.settings.debug_view;
	// Failed history allocation leaves the camera unjittered. Keep the requested TAA mode for the next frame.
	const bool fallback = passes.isTaaActive(view) && !frame.view.use_taa && passes.postprocess.tone_mapping.enabled;
	const bool fxaa = (view == EDebugRenderView::kFinal && passes.postprocess.isFxaaActive()) || fallback;
	// Allocation is atomic and precedes all callbacks, so retrying cannot advance history twice.
	bool recorded = recordFrame(recording, frame, output_target, output, delta_seconds, fxaa);
	FrameIssue issue{};
	if (!recorded)
	{
		issue = { recording.failure(), {}, frame.settings.render_width, frame.settings.render_height };
		if (fxaa && !render_device_.hasSubmissionFailure())
		{
			issue.retried = true;
			recorded = recordFrame(recording, frame, output_target, output, delta_seconds, false);
			issue.retry = recording.failure();
		}
	}
	if (!endFrame(frame)) return;
	if (recorded) recording.completeReadbacks();
#ifndef BOREAL_DEPLOY
	thumbnail_request_.clear();
	if (!recorded) thumbnail_ready_.clear();
#endif
	if (!recorded) invalidateMotionHistory();
	if (issue == last_issue_) return;
	last_issue_ = issue;
	if (!recorded && issue.retried)
	{
		LOG_ERROR("RenderGraph", "{}x{} frame failed during {}. Retry without FXAA failed during {}.",
			issue.width, issue.height, issue.initial, issue.retry);
	}
	else if (!recorded)
	{
		LOG_ERROR("RenderGraph", "{}x{} frame failed during {}.", issue.width, issue.height, issue.initial);
	}
	else if (issue.retried)
	{
		LOG_WARNING("RenderGraph", "{}x{} frame failed during {}. Retry without FXAA succeeded.", issue.width, issue.height, issue.initial);
	}
}


bool DeferredRenderer::recordFrame(FrameRecording& recording, const FrameContext& frame, ITexture& output_target,
	ERenderOutput output, float delta_seconds, bool fxaa)
{
	recording.beginDeclaration();
	GeometryFrame geometry{};
	std::optional<LightingResult> lighting;
	PostprocessResult postprocess{};
	FrameGraph targets(resources_, output_target, frame.settings.render_width, frame.settings.render_height);
	auto& graph = targets.graph;
	if (!passes_.geometry->addPasses(targets, frame, geometry)) return recording.fail("geometry declaration");
#ifndef BOREAL_DEPLOY
	if (frame.settings.passes.geometry.gbuffer && !editor_.addPickingPass(recording, targets, frame.prepared.draws.opaque,
		frame.view.camera, geometry.lod_view)) return recording.fail("viewport picking declaration");
#endif

	if (!passes_.lighting->addPasses(targets, frame, geometry, lighting)) return recording.fail("lighting declaration");
#ifndef BOREAL_DEPLOY
	if (editor_.hasWorldGrid() && !graph.addPass("Viewport grid", [&](RenderGraphBuilder& builder)
	{
		builder.read(targets.depth, EResourceState::kDepthWrite);
		targets.modifySceneColor(builder);
	}, [&](RenderGraphContext& context)
	{
		if (!lighting->plan.show_indirect && !lighting->plan.show_reflection_debug)
			editor_.drawWorldGrid(context.commands, frame.view.camera, lighting->scene_color, frame.resources.depth());
	})) return recording.fail("viewport grid declaration");
#endif

	if (frame.settings.passes.geometry.forward_translucency && !frame.prepared.draws.translucent.empty())
	{
		if (!graph.addPass("Forward translucency", [&](RenderGraphBuilder& builder)
		{
			if (geometry.use_gpu_culling) targets.readDraws(builder);
			if (targets.shadow_atlas) builder.read(*targets.shadow_atlas);
			builder.read(targets.depth);
			targets.modifySceneColor(builder);
		}, [&](RenderGraphContext& context) { passes_.translucency->record(context.commands, frame, geometry, *lighting); }))
			return recording.fail("translucency declaration");
	}

	if (!passes_.postprocess->addPasses(targets, frame, lighting, postprocess, output, delta_seconds, fxaa))
		return recording.fail("postprocess declaration");
#ifndef BOREAL_DEPLOY
	// Blend viewport decorations into the display image after exposure, temporal accumulation and FXAA.
	if (!editor_.addSelectionPass(targets, frame.prepared.draws, frame.view.camera, geometry.lod_view))
		return recording.fail("selection declaration");
	thumbnail_ready_.clear();
	if (!thumbnail_request_.empty())
	{
		if (const auto source = graph.findPreviewSource(thumbnail_request_))
		{
			auto& image = pass_map_.thumbnail;
			if (!image) image = render_device_.getResourceManager().createUniqueTexture({ 320, 180, 1, 1, kBackBufferFormat, true });
			if (image)
			{
				const auto target = graph.importTexture("Inspector thumbnail", *image);
				if (!graph.addPass("Inspector thumbnail", [&](RenderGraphBuilder& builder)
				{
					builder.read(*source, EResourceState::kShaderResource);
					builder.write(target, EResourceState::kRenderTarget);
					builder.finish(target, EResourceState::kShaderResource);
					builder.setSideEffect();
				}, [this, handle = *source, target, &frame](RenderGraphContext& context)
				{
					const auto& input = context.getTexture(handle);
					const auto& camera = frame.view.camera;
					using Mode = PassResourcePreview::Mode;
					pass_map_.preview().draw(context.commands, input, context.getTexture(target),
						isDepthTextureFormat(input.getDesc().format) ? Mode::kDepth : Mode::kHdr,
						{ camera.getNearPlane(), camera.getFarPlane() });
					thumbnail_texture_ = pass_map_.thumbnail.get();
					thumbnail_ready_ = thumbnail_request_;
				})) return recording.fail("thumbnail declaration");
			}
		}
	}
	target_previews_.clear();
	if (target_viewer_enabled_)
	{
		if (!pass_map_.addTargetPreviews(targets, render_device_.getResourceManager(), frame, lighting, target_previews_))
			return recording.fail("target preview declaration");
	}
	else
	{
		pass_map_.releaseTargetPreviews(render_device_.getResourceManager());
	}
	const auto read_frame = [&](RenderGraphBuilder& builder)
	{
		builder.read(targets.output);
		builder.read(targets.hdr);
		targets.readReflections(builder);
		targets.readLightingOutputs(builder);
		builder.read(targets.scene_color);
		targets.readGeometry(builder);
		if (targets.point_masks) builder.read(*targets.point_masks);
		builder.setSideEffect();
	};
	auto& inspector = pass_map_.inspector;
	inspector.sampling = false;
	inspector.copied = false;
	std::optional<GraphTextureHandle> pixel;
	const bool inspect_output = getPassResourcePreview() == EPassMapResource::kNone;
	if (target_viewer_enabled_ && pixel_uv_ && !inspector.fence)
	{
		inspector.pending = {};
		inspector.pending.resource = getPassResourcePreview();
		inspector.pending.view = frame.settings.debug_view;
		inspector.cursor = *pixel_uv_;
		auto& manager = render_device_.getResourceManager();
		if (inspect_output)
		{
			if (!inspector.display)
			{
				auto footprint = manager.createUniqueTexture({ 1, 1, 1, 1, kBackBufferFormat, true });
				if (footprint) inspector.display = render_device_.createTextureReadback(*footprint);
			}
			if (inspector.display) pixel = targets.output;
		}
		else
		{
			if (!inspector.texel) inspector.texel = manager.createUniqueTexture({ 1, 1, 1, 1, ETextureFormat::kRGBA32_Float, true });
			if (inspector.texel && !inspector.raw) inspector.raw = render_device_.createTextureReadback(*inspector.texel);
			if (inspector.raw)
			{
				pixel = graph.importTexture("Inspector texel", *inspector.texel);
				inspector.sampling = true;
			}
		}
	}
	if (!inspect_output)
	{
		if (!graph.addPass("Pass resource preview", [&](RenderGraphBuilder& builder)
		{
			read_frame(builder);
			PassMapDiagnostics::readPreview(builder, targets, postprocess, getPassResourcePreview());
			if (pixel) builder.write(*pixel, EResourceState::kRenderTarget);
			builder.write(targets.output, EResourceState::kRenderTarget);
			builder.finish(targets.output, output == ERenderOutput::kBackBuffer ? EResourceState::kPresent : EResourceState::kShaderResource);
		}, [&](RenderGraphContext& context)
		{
			recordPassMap(frame, geometry, *lighting, postprocess, output_target, &context.commands);
		})) return recording.fail("resource preview declaration");
	}
	else if (!graph.addGroup("Graph diagnostics", read_frame, [&]
	{
		recordPassMap(frame, geometry, *lighting, postprocess, output_target, nullptr);
	})) return recording.fail("diagnostics declaration");
	if (pixel && !graph.addPass("Pixel inspector readback", [&](RenderGraphBuilder& builder)
	{
		builder.read(*pixel, EResourceState::kCopySrc);
		if (inspect_output)
		{
			// The copy owns the final transition back to the presentation state.
			builder.write(*pixel);
			builder.finish(*pixel, output == ERenderOutput::kBackBuffer ? EResourceState::kPresent : EResourceState::kShaderResource);
		}
		builder.setSideEffect();
	}, [this, &inspector, handle = *pixel, inspect_output](RenderGraphContext& context)
	{
		auto& sample = inspector.pending;
		const auto& source = context.getTexture(handle);
		if (inspect_output)
		{
			sample.width = source.getWidth();
			sample.height = source.getHeight();
			sample.x = static_cast<uint32_t>(inspector.cursor.x * sample.width);
			sample.y = static_cast<uint32_t>(inspector.cursor.y * sample.height);
			inspector.copied = inspector.display->copyPixelFrom(context.commands, source, sample.x, sample.y);
		}
		else if (sample.width)
		{
			render_device_.copyTextureToReadback(context.commands, source, *inspector.raw);
			inspector.copied = true;
		}
	})) return recording.fail("pixel readback declaration");
#endif
	return graph.executeFrame(recording);
}


void DeferredRenderer::beginFrame()
{
#ifndef BOREAL_DEPLOY
	pass_map_.inspector.collect(render_device_, pixel_sample_);
#endif
	render_device_.getResourceManager().deferredReleases().collect();
}


RenderSceneInputs DeferredRenderer::sceneInputs(const scene::Scene& scene, const RenderViewFrame& view) const
{
	RenderSceneInputs inputs{
		.scene = scene,
		.previous_view_projection = view.previous_view_projection,
		.gbuffer = render_settings_.passes.geometry.gbuffer,
		.reset_motion = view.reset_motion,
	};
#ifndef BOREAL_DEPLOY
	editor_.applySceneInputs(inputs);
#endif
	return inputs;
}


FrameContext DeferredRenderer::prepareFrame(RenderViewFrame& view, const RenderSceneFrame& prepared)
{
	if (prepared.reset_motion)
	{
		passes_.invalidateMotionHistory();
	}
	view.applyJitter(passes_.postprocess->antiAliasing(), render_settings_.render_width, render_settings_.render_height);

	return {
		.view = view,
		.prepared = prepared,
		.settings = render_settings_,
		.resources = resources_,
		.depth_pyramids = passes_.depth_pyramids,
#ifndef BOREAL_DEPLOY
		.preview_sky = getPassResourcePreview() == EPassMapResource::kDiffuseSkyIrradiance,
		.preview_ao = getPassResourcePreview() == EPassMapResource::kSsao,
		.trace_stats = ray_trace_stats_enabled_,
		.traversal_stats = bvh_traversal_stats_enabled_
#endif
	};
}


#ifndef BOREAL_DEPLOY
void DeferredRenderer::recordPassMap(const FrameContext& frame, const GeometryFrame& geometry, const LightingResult& lighting,
	const PostprocessResult& postprocess, ITexture& output_target, ICommandList* commands)
{
	pass_map_.record({
		.context = frame,
		.geometry = geometry,
		.lighting = lighting,
		.postprocess = postprocess,
		.gpu_culling_available = passes_.geometry->supportsGpuCulling(),
		.sorted_translucent = lighting.draw_translucency && passes_.translucency->scheduledGpuSort()
	}, getPassResourcePreview(), output_target, commands);
}
#endif


bool DeferredRenderer::endFrame(const FrameContext& frame)
{
	const FenceValue frame_fence = render_device_.hasSubmissionFailure() ? kInvalidFenceValue : render_device_.executeDirectCommandLists();
	if (frame_fence == kInvalidFenceValue)
	{
		// Hold transient resources through shutdown. No history or readback belongs to this failed frame.
		transient_pool_.recordSubmission(kInvalidFenceValue);
		return false;
	}
	if (frame_fence)
	{
		last_frame_fence_ = frame_fence;
	}
#ifndef BOREAL_DEPLOY
	if (pass_map_.inspector.copied) pass_map_.inspector.fence = frame_fence;
#endif
	passes_.recordSubmission(frame_fence);
	transient_pool_.recordSubmission(frame_fence);
	render_view_.endFrame(frame.view);
	render_scene_->endFrame(frame.prepared, frame.settings.passes.geometry.gbuffer, frame_fence);
	if (!frame.settings.passes.geometry.gbuffer)
	{
		passes_.invalidateMotionHistory();
	}
	return true;
}


FenceValue DeferredRenderer::prepareSceneResources(const scene::Scene& scene)
{
	const FenceValue upload = render_scene_->prepareResources(scene);
	if (upload && upload != kInvalidFenceValue)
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
		passes_.lighting->setAmbientOcclusion(implementation))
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
			if (render_settings_.passes.isTaaActive(render_settings_.debug_view)) invalidateMotionHistory();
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

const RayTracingSelection& DeferredRenderer::getRayTracingSelection() const
{
	return passes_.lighting->getRayTracingSelection();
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
	const ViewportRenderSettings& settings, float delta_seconds, const FrameExecutor& execute)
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
	render(scene, camera, output_target, ERenderOutput::kTexture, delta_seconds, execute);
	if (render_device_.hasSubmissionFailure()) return {};
	const auto& actors = scene.getStaticMeshActors();
	if (viewport.pick_actor >= actors.size()) return {};
	return { actors[viewport.pick_actor], viewport.pick_node };
}
#endif


DeferredRenderer::~DeferredRenderer()
{
	render_device_.waitForDirectRelease(last_frame_fence_);
}


DeferredRenderer::DeferredRenderer(IRenderDevice& render_device, const RenderSettings& render_settings)
	: IRenderer(render_device, render_settings)
	, passes_(render_device)
	, transient_pool_(render_device, EGpuMemoryGroup::kFrame, TransientResourcePool::Reuse::kDirectQueue)
#ifndef BOREAL_DEPLOY
	, editor_(render_device, pipeline_state_manager_)
#endif
{}


bool DeferredRenderer::resizeFrameTargets(uint32_t width, uint32_t height)
{
	// Resize history atomically. The graph reserves view-sized attachments during recording.
	render_device_.getResourceManager().deferredReleases().collect();
	FrameTargetResize targets(render_device_.getResourceManager());
	resources_.stageDefaults(targets);
	passes_.resize(width, height, targets);
	if (!resources_.applyResize(targets)) return false;
	transient_pool_.retireAll();
	return true;
}


}  // namespace render
