#pragma once

#include <memory>


namespace scene {
class Camera;
struct DirectionalLight;
}  // namespace scene


namespace render {

class ICommandList;
class IPipelineStateManager;
class ITexture;


class ISkyPass
{
public:
	static std::unique_ptr<ISkyPass> create(IPipelineStateManager& pipeline_state_manager);

	virtual ~ISkyPass() = default;

	virtual void record(ICommandList& command_list, const scene::Camera& camera, ITexture& depth, ITexture& lighting_target,
		const ITexture& environment_radiance, const scene::DirectionalLight* sun) = 0;
};

}  // namespace render
