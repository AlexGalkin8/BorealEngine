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

	auto& releases = device_.getResourceManager().deferredReleases();
	releases.retire(std::move(pass_), releases.lastSubmission());
	pass_ = std::move(replacement);
	return true;
}


bool AmbientOcclusion::addPasses(const scene::Camera& camera, AmbientOcclusionInputs inputs, const RenderPassSettings& passes,
	bool use_diffuse_ibl, AmbientOcclusionFrame& result, GraphValueHandle receivers, GraphValueHandle ready)
{
	auto& graph = inputs.targets.graph;
	const bool enabled = passes.ambient_occlusion.enabled && (use_diffuse_ibl || inputs.preview);
	GraphTextureHandle visibility{};
	if (enabled && !pass_->addPasses(camera, inputs, passes, visibility)) return false;
	if (enabled) inputs.targets.ambient_occlusion = visibility;
	return graph.addPass("Ambient occlusion", [&](RenderGraphBuilder& builder)
	{
		builder.read(receivers);
		if (enabled) builder.read(visibility);
		builder.write(ready);
	}, [this, enabled, visibility, inputs, use_diffuse_ibl, &result](RenderGraphContext& context)
	{
		if (!enabled || !inputs.needed())
		{
			invalidateHistory();
			return;
		}
		result = { &context.getTexture(visibility), use_diffuse_ibl && !inputs.sky, pass_->usedNrd() };
	});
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
