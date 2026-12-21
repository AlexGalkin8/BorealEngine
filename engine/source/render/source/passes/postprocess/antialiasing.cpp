#include "antialiasing.hpp"

#include "frametargetresize.hpp"
#include "fxaapass.hpp"
#include "interface/renderdevice.h"
#include "postprocessinputs.hpp"
#include "taapass.hpp"

#include <engine/core/utility/assert.h>

#include <algorithm>
#include <utility>


namespace render {

std::unique_ptr<AntiAliasing> AntiAliasing::create(
	IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager, ETaaImplementation implementation)
{
	auto taa = ITaaPass::create(render_device, pipeline_state_manager, implementation);
	ASSERT_MSG_RETURN_NULL(taa, "Failed to create the initial TAA pass");
	auto fxaa = FxaaPass::create(render_device, pipeline_state_manager);
	ASSERT_MSG_RETURN_NULL(fxaa, "Failed to create the FXAA pass");
	return std::unique_ptr<AntiAliasing>(new AntiAliasing(render_device, std::move(taa), std::move(fxaa)));
}


AntiAliasing::AntiAliasing(IRenderDevice& render_device, std::unique_ptr<ITaaPass> taa_pass, std::unique_ptr<FxaaPass> fxaa_pass)
	: render_device_(render_device)
	, taa_pass_(std::move(taa_pass))
	, fxaa_pass_(std::move(fxaa_pass))
{}


AntiAliasing::~AntiAliasing() = default;


math::Vector2 AntiAliasing::getTaaJitterPixels() const
{
	return taa_pass_->getJitterPixels();
}


void AntiAliasing::resize(uint32_t width, uint32_t height, FrameTargetResize& targets)
{
	taa_pass_->resize(width, height, targets);
	fxaa_pass_->resize(width, height, targets);
}


bool AntiAliasing::setTaaImplementation(
	IPipelineStateManager& pipeline_state_manager, ETaaImplementation implementation, uint32_t width, uint32_t height)
{
	std::unique_ptr<ITaaPass> replacement = ITaaPass::create(render_device_, pipeline_state_manager, implementation);
	ASSERT_MSG_RETURN(replacement, false, "Failed to create the requested TAA pass");

	FrameTargetResize targets(render_device_.getResourceManager());
	replacement->resize(width, height, targets);
	ASSERT_MSG_RETURN(targets.apply(), false, "Failed to allocate the requested TAA history");

	auto& releases = render_device_.getResourceManager().deferredReleases();
	releases.retire(std::move(taa_pass_), releases.lastSubmission());
	taa_pass_ = std::move(replacement);
	return true;
}


void AntiAliasing::invalidateTaaHistory()
{
	taa_pass_->invalidateHistory();
}


AntiAliasingFrame AntiAliasing::prepare(const PostprocessInputs& inputs, const PostprocessSettings& settings, EDebugRenderView view)
{
	const bool final_output = settings.enabled && view == EDebugRenderView::kFinal;
	if (final_output && inputs.use_taa && !settings.anti_aliasing.fxaa)
	{
		const TaaInputs taa{ inputs.lighting_hdr, inputs.depth, inputs.motion_vectors, inputs.jitter_pixels, inputs.near_plane, inputs.far_plane };
		return { .temporal_color = &taa_pass_->execute(taa) };
	}

	invalidateTaaHistory();
	if (view == EDebugRenderView::kFinal && settings.isFxaaActive())
	{
		return { .fxaa_input = &fxaa_pass_->getInput() };
	}
	return {};
}


void AntiAliasing::resolveFxaa(ITexture& output, EResourceState output_state, uint32_t search_steps) const
{
	fxaa_pass_->execute(output, output_state, std::clamp(search_steps, 1u, 8u));
}

}  // namespace render
