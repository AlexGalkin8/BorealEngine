#include "ambientocclusion.hpp"

#include "frametargetresize.hpp"
#include "interface/renderdevice.h"

#include <engine/core/utility/assert.h>

#include <utility>


namespace render {

std::unique_ptr<AmbientOcclusion> AmbientOcclusion::create(IRenderDevice& device, IPipelineStateManager& pipelines, EAmbientOcclusion method)
{
	auto pass = IAmbientOcclusionPass::create(device, pipelines, method);
	if (!pass)
	{
		return nullptr;
	}
	return std::unique_ptr<AmbientOcclusion>(new AmbientOcclusion(device, pipelines, std::move(pass)));
}


AmbientOcclusion::AmbientOcclusion(IRenderDevice& device, IPipelineStateManager& pipelines, std::unique_ptr<IAmbientOcclusionPass> pass)
	: device_(device)
	, pipelines_(pipelines)
	, pass_(std::move(pass))
{}


bool AmbientOcclusion::setImplementation(EAmbientOcclusion method, uint32_t width, uint32_t height)
{
	auto replacement = IAmbientOcclusionPass::create(device_, pipelines_, method);
	ASSERT_MSG_RETURN(replacement, false, "Failed to create the requested ambient occlusion pass");

	FrameTargetResize targets(device_.getResourceManager());
	replacement->resize(width, height, targets);
	ASSERT_MSG_RETURN(targets.apply(), false, "Failed to allocate the requested ambient occlusion targets");

	auto& releases = device_.getResourceManager().deferredReleases();
	releases.retire(std::move(pass_), releases.lastSubmission());
	pass_ = std::move(replacement);
	return true;
}


AmbientOcclusionFrame AmbientOcclusion::execute(const scene::Camera& camera, const AmbientOcclusionInputs& inputs,
	const RenderPassSettings& passes, EDebugRenderView view, bool use_diffuse_ibl, const ITexture* sky_irradiance)
{
	// Traced sky irradiance already includes visibility. The AO preview can still request the mask independently.
	const bool use_for_lighting = use_diffuse_ibl && !sky_irradiance;
	if (!passes.ambient_occlusion.enabled || (!use_for_lighting && view != EDebugRenderView::kAmbientOcclusion))
	{
		invalidateHistory();
		return {};
	}

	const ITexture& visibility = pass_->execute(camera, inputs, passes);
	return { &visibility, use_for_lighting, pass_->usedNrd() };
}


void AmbientOcclusion::resize(uint32_t width, uint32_t height, FrameTargetResize& targets)
{
	pass_->resize(width, height, targets);
}


void AmbientOcclusion::invalidateHistory()
{
	pass_->invalidateHistory();
}


void AmbientOcclusion::recordSubmission(FenceValue fence)
{
	pass_->recordSubmission(fence);
}

}  // namespace render
