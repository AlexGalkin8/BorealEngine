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

	bool setImplementation(EAmbientOcclusion method, uint32_t width, uint32_t height);
	AmbientOcclusionFrame execute(const scene::Camera& camera, const AmbientOcclusionInputs& inputs,
		const RenderPassSettings& passes, EDebugRenderView view, bool use_diffuse_ibl, const ITexture* sky_irradiance);

	void resize(uint32_t width, uint32_t height, FrameTargetResize& targets);
	void invalidateHistory();
	void recordSubmission(FenceValue fence);

private:
	AmbientOcclusion(IRenderDevice& device, IPipelineStateManager& pipelines, std::unique_ptr<IAmbientOcclusionPass> pass);

	IRenderDevice& device_;
	IPipelineStateManager& pipelines_;
	std::unique_ptr<IAmbientOcclusionPass> pass_;
};

}  // namespace render
