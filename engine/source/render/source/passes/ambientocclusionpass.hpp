#pragma once

#include <engine/render/renderer.h>

#include <cstdint>
#include <memory>


namespace scene {
class Camera;
}  // namespace scene


namespace render {

class FrameTargetResize;
class IRenderDevice;
class IPipelineStateManager;
class ITexture;


class IAmbientOcclusionPass
{
public:
	template<EAmbientOcclusion implementation>
	static std::unique_ptr<IAmbientOcclusionPass> create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager) = delete;

	static std::unique_ptr<IAmbientOcclusionPass> create(
		IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager, EAmbientOcclusion implementation);

	virtual ~IAmbientOcclusionPass() = default;

	virtual void resize(uint32_t width, uint32_t height, FrameTargetResize& targets) = 0;
	virtual void releaseTargets() = 0;
	virtual void execute(const scene::Camera& camera, ITexture& depth, const ITexture& world_normal, const RenderPassSettings& passes) const = 0;

	virtual ITexture& getOutput(bool filtered = true) const = 0;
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
