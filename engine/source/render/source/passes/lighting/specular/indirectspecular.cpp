#include "indirectspecular.hpp"

#include "lightingplan.hpp"
#include "passes/lighting/diffuse/softwaregipass.hpp"
#include "screenspacereflectionspass.hpp"

#include <utility>


namespace render {

std::unique_ptr<IndirectSpecular> IndirectSpecular::create(IRenderDevice& device, IPipelineStateManager& pipelines)
{
	auto screen = ScreenSpaceReflectionsPass::create(device, pipelines);
	if (!screen)
	{
		return nullptr;
	}
	return std::unique_ptr<IndirectSpecular>(new IndirectSpecular(std::move(screen)));
}


IndirectSpecular::IndirectSpecular(std::unique_ptr<ScreenSpaceReflectionsPass> screen)
	: screen_(std::move(screen))
{}


IndirectSpecular::~IndirectSpecular() = default;


void IndirectSpecular::resize(uint32_t width, uint32_t height, FrameTargetResize& targets)
{
	screen_->resize(width, height, targets);
}


const ITexture* IndirectSpecular::traceScreen(const IndirectSpecularFrame& frame, const SoftwareGiReceivers& receivers) const
{
	const ScreenSpaceReflectionsInputs inputs{
		receivers.depth, receivers.normal, receivers.material, frame.depth_pyramid, receivers.geometric_normal
	};
	const auto& specular = frame.passes.indirect_specular;
	return screen_->execute(frame.camera, inputs, specular.ssr_max_trace_distance, specular.ssr_noise_pattern, specular.ssr_step_count)
		? &screen_->getHitTexture() : nullptr;
}


void IndirectSpecular::preparePrimary(IndirectSpecularFrame& frame, SoftwareGiReceivers& receivers, const ITexture* depth_pyramid) const
{
	// SSR and SSGI can select different traversal methods even when they share the same pyramid.
	frame.depth_pyramid = frame.paths.ssr_hierarchy ? depth_pyramid : nullptr;
	frame.hits = frame.paths.hybrid_specular ? traceScreen(frame, receivers) : nullptr;
	frame.early_ssr = frame.hits != nullptr;
	receivers.ssr_hits = frame.hits;
	receivers.ssr_source_lighting = frame.early_ssr ? &frame.lighting : nullptr;
	receivers.ssr_hierarchical = frame.early_ssr && frame.depth_pyramid;
}


ITexture& IndirectSpecular::resolve(IndirectSpecularFrame& frame, const SoftwareGiReceivers& receivers,
	const SpecularTraceInputs& trace, const ITexture& specular_ibl, const ITexture& specular_response) const
{
	frame.software_output = frame.paths.trace_software_specular && trace.software
		? trace.software->resolveSpecular(frame.camera, receivers, trace.lights, trace.environment, frame.passes, trace.primary)
		: nullptr;
	if (trace.software && !frame.software_output)
	{
		trace.software->invalidateSpecularHistory();
	}

	// Hybrid rays already consumed the early hit confidence. Only standalone SSR needs a late trace.
	if (!frame.paths.hybrid_specular && frame.paths.trace_reflections)
	{
		frame.hits = traceScreen(frame, receivers);
	}
	frame.composite_ssr = frame.plan.wants_ssr && frame.hits;
	if (!frame.composite_ssr && !frame.software_output && !frame.plan.show_reflection_debug)
	{
		return frame.lighting;
	}

	const auto output = frame.plan.show_reflection_sources ? EReflectionCompositeOutput::kSources :
		(frame.plan.show_software_specular ? EReflectionCompositeOutput::kSoftwareSpecular : EReflectionCompositeOutput::kSceneColor);
	frame.composite_output = &screen_->composite(frame.lighting, specular_ibl, specular_response, frame.software_output,
		frame.composite_ssr, frame.early_ssr && frame.software_output, output);
	return *frame.composite_output;
}

}  // namespace render
