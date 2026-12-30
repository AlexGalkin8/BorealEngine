#include "ambientocclusion.hpp"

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


bool AmbientOcclusion::setImplementation(EAmbientOcclusion method)
{
	auto replacement = IAmbientOcclusionPass::create(device_, pipelines_, method);
	ASSERT_MSG_RETURN(replacement, false, "Failed to create the requested ambient occlusion pass");

	auto& releases = device_.getResourceManager().deferredReleases();
	releases.retire(std::move(pass_), releases.lastSubmission());
	pass_ = std::move(replacement);
	return true;
}


bool AmbientOcclusion::addPasses(const scene::Camera& camera, AmbientOcclusionInputs inputs, const RenderPassSettings& passes)
{
	if (!inputs.for_lighting && !inputs.preview) return true;
	GraphTextureHandle visibility{};
	if (!pass_->addPasses(camera, inputs, passes, visibility)) return false;
	inputs.targets.ambient_occlusion = visibility;
	return true;
}


AmbientOcclusionFrame AmbientOcclusion::resolve(RenderGraphContext& context, const AmbientOcclusionInputs& inputs)
{
	// Traced sky may suppress AO at execution time. Only read an output from a surviving pass.
	if (!inputs.needed())
	{
		invalidateHistory();
		return {};
	}
	return { &context.getTexture(*inputs.targets.ambient_occlusion), inputs.for_lighting && !inputs.sky, pass_->usedNrd() };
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
