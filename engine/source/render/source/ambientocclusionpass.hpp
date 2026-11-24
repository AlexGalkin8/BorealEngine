#pragma once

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
	static std::unique_ptr<IAmbientOcclusionPass> create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager);

	virtual ~IAmbientOcclusionPass() = default;

	virtual void resize(uint32_t width, uint32_t height, FrameTargetResize& targets) = 0;
	virtual void execute(const scene::Camera& camera, ITexture& depth, const ITexture& world_normal) const = 0;

	virtual ITexture& getOutput() const = 0;
};

}  // namespace render
