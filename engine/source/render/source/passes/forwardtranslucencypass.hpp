#pragma once

#include "staticmeshdraw.hpp"

#include <memory>


namespace scene {
class Camera;
struct DirectionalLight;
}  // namespace scene


namespace render {

class IRenderDevice;
class ITexture;


class ForwardTranslucencyPass
{
public:
	static std::unique_ptr<ForwardTranslucencyPass> create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager);

	void execute(const StaticMeshDrawList& translucent_draws, const scene::Camera& camera, const scene::DirectionalLight& light,
		const ITexture& diffuse_irradiance, bool has_diffuse_irradiance, ITexture& opaque_depth, ITexture& scene_color_hdr) const;

private:
	ForwardTranslucencyPass(IRenderDevice& render_device, const StaticMeshPipelines& pipelines);

private:
	IRenderDevice& render_device_;
	StaticMeshPipelines pipelines_;
};

}  // namespace render
