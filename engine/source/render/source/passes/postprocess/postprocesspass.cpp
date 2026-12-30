#include "postprocesspass.hpp"

#include "framecontext.hpp"
#include "interface/commandlist.h"
#include "passes/lighting/lighting.hpp"
#include "tonemappingpass.hpp"
#include "rendergraph/framegraph.hpp"

#include <engine/core/utility/assert.h>
#include <engine/core/utility/profiler.h>
#include <engine/render/renderer.h>

#include <utility>


namespace render {

std::unique_ptr<PostprocessPass> PostprocessPass::create(
	IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager, ETaaImplementation implementation)
{
	auto tone_mapping = ToneMappingPass::create(pipeline_state_manager);
	if (!tone_mapping)
	{
		return nullptr;
	}
	std::unique_ptr<Exposure> exposure = Exposure::create(render_device, pipeline_state_manager);
	ASSERT_MSG_RETURN_NULL(exposure, "Failed to initialize exposure metering");
	auto anti_aliasing = AntiAliasing::create(render_device, pipeline_state_manager, implementation);
	if (!anti_aliasing)
	{
		return nullptr;
	}
	return std::unique_ptr<PostprocessPass>(new PostprocessPass(std::move(tone_mapping), std::move(anti_aliasing), std::move(exposure)));
}


void PostprocessPass::resize(uint32_t width, uint32_t height, FrameTargetResize& targets)
{
	anti_aliasing_->resize(width, height, targets);
}


void PostprocessPass::invalidateExposureHistory()
{
	exposure_->invalidateHistory();
}


namespace {

const ITexture& debugSource(const FrameContext& frame, const LightingResult& lighting)
{
#ifndef BOREAL_DEPLOY
	const auto gbuffer = frame.resources.getGBuffer();
	switch (frame.settings.debug_view)
	{
	case EDebugRenderView::kGeometricNormal: return gbuffer.geometric_normal;
	case EDebugRenderView::kEmissive:
	case EDebugRenderView::kMaterialOcclusion: return gbuffer.emissive;
	case EDebugRenderView::kMaterialSpecular: return gbuffer.specular;
	case EDebugRenderView::kDiffuseSkyRaw:
	case EDebugRenderView::kDiffuseSkyHdr:
		return lighting.debug.sky_irradiance ? *lighting.debug.sky_irradiance : frame.resources.black();
	default: break;
	}
#endif
	return lighting.postprocess_color;
}


PostprocessInputs makeInputs(const FrameContext& frame, const LightingResult& lighting)
{
	const auto gbuffer = frame.resources.getGBuffer();
	return {
		lighting.postprocess_color,
		gbuffer.depth,
		gbuffer.base_color,
		gbuffer.normal,
		gbuffer.material,
		lighting.ao.outputOr(frame.resources.white()),
		gbuffer.motion,
		lighting.shadows.preview ? *lighting.shadows.preview : lighting.shadows.visibilityOr(frame.resources.white()),
		lighting.reflection_preview,
		frame.view.jitter_pixels,
		frame.view.camera.getNearPlane(),
		frame.view.camera.getFarPlane()
	};
}

}  // namespace


bool PostprocessPass::addPasses(FrameGraph& targets, const FrameContext& frame, const std::optional<LightingResult>& lighting,
	PostprocessResult& result, ERenderOutput render_output, float delta_seconds, bool fxaa)
{
	auto& graph = targets.graph;
	const auto& settings = frame.settings.passes.postprocess;
	result.view = frame.settings.debug_view == EDebugRenderView::kReflectionSources ? EDebugRenderView::kLightingHDR : frame.settings.debug_view;
	if (frame.view.use_taa)
	{
		if (!anti_aliasing_->addTemporalPass(targets, frame, result.temporal_color)) return false;
	}
	else anti_aliasing_->invalidateTaaHistory();
	if (!exposure_->addPasses(targets, result.temporal_color, settings, result.view, delta_seconds, result.exposure)) return false;

	const EResourceState output_state = render_output == ERenderOutput::kBackBuffer ? EResourceState::kPresent : EResourceState::kShaderResource;
	const ITexture::Desc desc{ frame.settings.render_width, frame.settings.render_height, 1, 1, kBackBufferFormat, true };
	const auto color = fxaa ? graph.createTexture("FxaaInput", desc) : targets.output;
	if (fxaa) targets.fxaa_input = color;
	const bool resolve = frame.settings.debug_view != EDebugRenderView::kFinal || !settings.enabled;
	if (!graph.addPass(resolve ? "Resolve output" : "Postprocess", [&](RenderGraphBuilder& builder)
	{
		targets.readGeometry(builder);
		builder.read(targets.scene_color);
		builder.read(targets.hdr);
		targets.readReflections(builder);
		targets.readLightingOutputs(builder);
		if (result.temporal_color) graph.read(builder, "TAA color", *result.temporal_color);
		if (result.exposure.adapted) graph.read(builder, "Adapted exposure", *result.exposure.adapted);
		builder.write(color, EResourceState::kRenderTarget);
		if (!fxaa) builder.finish(color, output_state);
	}, [&, color, fxaa, resolve](RenderGraphContext& context)
	{
		PROFILE_CPU("Postprocess");
		ITexture& destination = context.getTexture(color);
		if (fxaa && destination.getName() != "FxaaInput") SET_RENDER_OBJECT_DEBUG_NAME(destination, "FxaaInput");
		ToneMappingParams params{};
		if (resolve)
		{
			params.resolve_only = true;
			params.debug_view = result.view == EDebugRenderView::kFinal ? EDebugRenderView::kLightingHDR : result.view;
			if (result.view != EDebugRenderView::kFinal) params.exposure = result.exposure.multiplier;
		}
		else if (result.temporal_color && settings.anti_aliasing.taa_debug_view != ETaaDebugView::kOff)
		{
			params.taa_debug_view = settings.anti_aliasing.taa_debug_view;
		}
		else
		{
			params.exposure = result.exposure.multiplier;
			params.debug_view = settings.tone_mapping.enabled ? result.view : EDebugRenderView::kLightingHDR;
			params.auto_exposure = result.exposure.adapted;
			if (settings.tone_mapping.enabled) result.tone_mapped_color = &destination;
		}
		const auto& hdr = !resolve && result.temporal_color ? *result.temporal_color : debugSource(frame, *lighting);
		tone_mapping_->record(context.commands, makeInputs(frame, *lighting), hdr, destination, params);
	})) return false;

	return !fxaa || graph.addPass("FXAA", [&](RenderGraphBuilder& builder)
	{
		builder.read(color, EResourceState::kShaderResource);
		builder.write(targets.output, EResourceState::kRenderTarget);
		builder.finish(targets.output, output_state);
	}, [&, this, color](RenderGraphContext& context)
	{
		anti_aliasing_->recordFxaa(context.commands, context.getTexture(color), context.getTexture(targets.output),
			settings.anti_aliasing.fxaa_search_steps);
		result.fxaa_applied = true;
	});
}


PostprocessPass::~PostprocessPass() = default;


PostprocessPass::PostprocessPass(std::unique_ptr<ToneMappingPass> tone_mapping, std::unique_ptr<AntiAliasing> anti_aliasing,
	std::unique_ptr<Exposure> exposure)
	: tone_mapping_(std::move(tone_mapping))
	, anti_aliasing_(std::move(anti_aliasing))
	, exposure_(std::move(exposure))
{}

}  // namespace render
