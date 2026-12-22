#include "postprocesspass.hpp"

#include "framecontext.hpp"
#include "interface/commandlist.h"
#include "passes/lighting/lighting.hpp"
#include "tonemappingpass.hpp"

#include <engine/core/utility/assert.h>
#include <engine/core/utility/profiler.h>
#include <engine/render/renderer.h>

#include <utility>


namespace render {

std::unique_ptr<PostprocessPass> PostprocessPass::create(
	IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager, ETaaImplementation implementation)
{
	auto tone_mapping = ToneMappingPass::create(render_device, pipeline_state_manager);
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


PostprocessResult PostprocessPass::execute(const FrameContext& frame, const LightingResult& lighting, ITexture& output,
	ERenderOutput render_output, float delta_seconds)
{
	PROFILE_CPU("Postprocess");
	const auto& settings = frame.settings.passes.postprocess;
	const EDebugRenderView debug_view = lighting.plan.show_reflection_sources ? EDebugRenderView::kLightingHDR : frame.settings.debug_view;
	const PostprocessInputs inputs = {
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
		frame.settings.passes.isTaaActive(debug_view)
	};
	const EResourceState output_state = render_output == ERenderOutput::kBackBuffer ? EResourceState::kPresent : EResourceState::kShaderResource;
	const AntiAliasingFrame aa = anti_aliasing_->prepare(inputs, settings, debug_view);
	const ITexture& temporal_color_hdr = aa.temporal_color ? *aa.temporal_color : inputs.lighting_hdr;
	const bool taa_debug = aa.temporal_color && settings.anti_aliasing.taa_debug_view != ETaaDebugView::kOff;
	PostprocessResult result{
		.view = debug_view,
		.exposure = exposure_->prepare(temporal_color_hdr, settings, debug_view, taa_debug, delta_seconds),
		.temporal_color = aa.temporal_color
	};
	if (debug_view != EDebugRenderView::kFinal)
	{
		tone_mapping_->execute(inputs, inputs.lighting_hdr, output, output_state,
			{ .exposure = result.exposure.multiplier, .debug_view = debug_view, .resolve_only = true });
		return result;
	}
	if (!settings.enabled)
	{
		tone_mapping_->execute(inputs, inputs.lighting_hdr, output, output_state,
			{ .debug_view = EDebugRenderView::kLightingHDR, .resolve_only = true });
		return result;
	}

	if (taa_debug)
	{
		tone_mapping_->execute(inputs, temporal_color_hdr, output, output_state, { .taa_debug_view = settings.anti_aliasing.taa_debug_view });
		return result;
	}

	ITexture& tone_mapped_output = aa.fxaa_input ? *aa.fxaa_input : output;
	result.tone_mapped_color = settings.tone_mapping.enabled ? &tone_mapped_output : nullptr;
	const ToneMappingParams params{
		.exposure = result.exposure.multiplier,
		.debug_view = settings.tone_mapping.enabled ? debug_view : EDebugRenderView::kLightingHDR,
		.auto_exposure = result.exposure.adapted
	};
	tone_mapping_->execute(inputs, temporal_color_hdr, tone_mapped_output, aa.fxaa_input ? EResourceState::kShaderResource : output_state, params);
	if (aa.fxaa_input)
	{
		anti_aliasing_->resolveFxaa(output, output_state, settings.anti_aliasing.fxaa_search_steps);
	}
	return result;
}


PostprocessPass::~PostprocessPass() = default;


PostprocessPass::PostprocessPass(std::unique_ptr<ToneMappingPass> tone_mapping, std::unique_ptr<AntiAliasing> anti_aliasing,
	std::unique_ptr<Exposure> exposure)
	: tone_mapping_(std::move(tone_mapping))
	, anti_aliasing_(std::move(anti_aliasing))
	, exposure_(std::move(exposure))
{}

}  // namespace render
