#include "indirectspecular.hpp"
#include "frameresources.hpp"

#include "passes/lighting/lightingplan.hpp"
#include "passes/lighting/diffuse/softwaregipass.hpp"
#include "screenspacereflectionspass.hpp"

#include <engine/core/utility/log.h>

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


void IndirectSpecular::traceScreen(ICommandList& commands, IndirectSpecularFrame& frame, const GBufferTargets& gbuffer,
	const ITexture* depth_pyramid) const
{
	const ScreenSpaceReflectionsInputs inputs{
		gbuffer.depth, gbuffer.normal, gbuffer.material, frame.paths.ssr_hierarchy ? depth_pyramid : nullptr, &gbuffer.geometric_normal
	};
	const auto& specular = frame.passes.indirect_specular;
	frame.hits = screen_->record(commands, frame.camera, inputs, specular.ssr_max_trace_distance, specular.ssr_noise_pattern, specular.ssr_step_count)
		? &screen_->getHitTexture() : nullptr;
}


void IndirectSpecular::declareTargets(FrameGraph& targets, bool trace, bool composite) const
{
	screen_->declareTargets(targets, trace, composite);
}


void IndirectSpecular::preparePrimary(IndirectSpecularFrame& frame, SoftwareGiReceivers& receivers, const ITexture* depth_pyramid) const
{
	// SSR and SSGI can select different traversal methods even when they share the same pyramid.
	frame.depth_pyramid = frame.paths.ssr_hierarchy ? depth_pyramid : nullptr;
	frame.early_ssr = frame.paths.hybrid_specular && frame.hits;
	receivers.ssr_hits = frame.early_ssr ? frame.hits : nullptr;
	receivers.ssr_source_lighting = frame.early_ssr ? &frame.lighting : nullptr;
	receivers.ssr_hierarchical = frame.early_ssr && frame.depth_pyramid;
}


void IndirectSpecular::composite(ICommandList& commands, IndirectSpecularFrame& frame, const ITexture& specular_ibl,
	const ITexture& specular_response) const
{
	frame.composite_ssr = frame.plan.wants_ssr && frame.hits;
	if (!frame.composite_ssr && !frame.software_output && !frame.plan.show_reflection_debug)
	{
		return;
	}

	const auto output = frame.plan.show_reflection_sources ? EReflectionCompositeOutput::kSources :
		(frame.plan.show_software_specular ? EReflectionCompositeOutput::kSoftwareSpecular : EReflectionCompositeOutput::kSceneColor);
	frame.composite_output = &screen_->composite(commands, frame.lighting, specular_ibl, specular_response, frame.software_output,
		frame.composite_ssr, frame.early_ssr && frame.software_output, output);
}

}  // namespace render
