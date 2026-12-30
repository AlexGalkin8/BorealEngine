#pragma once

#include "ambientocclusionpass.hpp"


namespace render {

struct AmbientOcclusionFrame
{
	const ITexture* visibility = nullptr;
	bool used_for_lighting = false;
	bool nrd_active = false;

	const ITexture& outputOr(const ITexture& white) const { return visibility ? *visibility : white; }
};


class AmbientOcclusion final
{
public:
	static std::unique_ptr<AmbientOcclusion> create(IRenderDevice& device, IPipelineStateManager& pipelines, EAmbientOcclusion method);

	bool setImplementation(EAmbientOcclusion method);
	bool addPasses(const scene::Camera& camera, AmbientOcclusionInputs inputs, const RenderPassSettings& passes);
	AmbientOcclusionFrame resolve(RenderGraphContext& context, const AmbientOcclusionInputs& inputs);

	void invalidateHistory();
	void recordSubmission(FenceValue fence);

private:
	AmbientOcclusion(IRenderDevice& device, IPipelineStateManager& pipelines, std::unique_ptr<IAmbientOcclusionPass> pass);

	IRenderDevice& device_;
	IPipelineStateManager& pipelines_;
	std::unique_ptr<IAmbientOcclusionPass> pass_;
};

}  // namespace render
