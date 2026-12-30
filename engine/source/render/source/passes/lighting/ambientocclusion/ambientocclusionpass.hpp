#pragma once

#include "rendergraph/framegraph.hpp"
#include <engine/render/renderer.h>

#include <cstdint>
#include <memory>


namespace scene {
class Camera;
}  // namespace scene


namespace render {

class IRenderDevice;
class IPipelineStateManager;
class ITexture;

struct AmbientOcclusionInputs
{
	FrameGraph& targets;
	const ITexture*& sky;
	std::optional<GraphTextureHandle> sky_handle;
	bool preview;
	bool for_lighting;

	bool needed() const { return preview || (for_lighting && !sky); }

	void declare(RenderGraphBuilder& builder) const
	{
		if (sky_handle) builder.read(*sky_handle);
		builder.when([inputs = *this] { return inputs.needed(); });
	}
};


class IAmbientOcclusionPass
{
public:
	template<EAmbientOcclusion implementation>
	static std::unique_ptr<IAmbientOcclusionPass> create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager) = delete;

	static std::unique_ptr<IAmbientOcclusionPass> create(
		IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager, EAmbientOcclusion implementation);

	virtual ~IAmbientOcclusionPass() = default;

	virtual bool addPasses(const scene::Camera& camera, AmbientOcclusionInputs inputs, const RenderPassSettings& passes, GraphTextureHandle& output) = 0;

	virtual bool usedNrd() const { return false; }
	virtual void invalidateHistory() {}
	virtual void recordSubmission(FenceValue) {}
};

template<>
std::unique_ptr<IAmbientOcclusionPass> IAmbientOcclusionPass::create<EAmbientOcclusion::kRaster>(
	IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager);

template<>
std::unique_ptr<IAmbientOcclusionPass> IAmbientOcclusionPass::create<EAmbientOcclusion::kCompute>(
	IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager);

template<>
std::unique_ptr<IAmbientOcclusionPass> IAmbientOcclusionPass::create<EAmbientOcclusion::kXeGtao>(
	IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager);

}  // namespace render
