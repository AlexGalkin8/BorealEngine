#pragma once

#include <memory>


namespace scene {
class Camera;
struct DirectionalLight;
}  // namespace scene


namespace render {

class IRenderDevice;
class IPipelineStateManager;
class ITexture;


class ISkyPass
{
public:
	static std::unique_ptr<ISkyPass> create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager);

	virtual ~ISkyPass() = default;

	virtual void execute(const scene::Camera& camera, ITexture& depth, ITexture& lighting_target,
		const ITexture* environment_radiance, const scene::DirectionalLight* sun) = 0;
};

}  // namespace render
