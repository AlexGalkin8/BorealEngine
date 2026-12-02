#pragma once

#include "interface/common.h"
#include "staticmeshdraw.hpp"

#include <array>
#include <memory>


namespace scene {
class Camera;
struct DirectionalLight;
}  // namespace scene


namespace render {

class IBuffer;
class IRenderDevice;
class ITexture;
struct DirectionalShadowSamplingConstants;


struct ForwardTranslucencyInputs
{
	const ITexture& diffuse_irradiance;
	float diffuse_ibl_intensity;
	ITexture& opaque_depth;
	ITexture& scene_color_hdr;
	ITexture& shadow_atlas;
	const DirectionalShadowSamplingConstants* shadow_constants;
};


class ForwardTranslucencyPass
{
public:
	static std::unique_ptr<ForwardTranslucencyPass> create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager);

	void execute(const StaticMeshDrawList& translucent_draws, const scene::Camera& camera, const scene::DirectionalLight& light,
		const ForwardTranslucencyInputs& inputs);
	void recordSubmission(FenceValue fence);

private:
	ForwardTranslucencyPass(IRenderDevice& render_device, const StaticMeshPipelines& pipelines,
		const std::array<IBuffer*, kBackBufferCount>& lighting_buffers);

private:
	IRenderDevice& render_device_;
	StaticMeshPipelines pipelines_;
	std::array<IBuffer*, kBackBufferCount> lighting_buffers_;
	std::array<FenceValue, kBackBufferCount> lighting_fences_{};
	uint32_t lighting_slot_ = 0;
};

}  // namespace render
