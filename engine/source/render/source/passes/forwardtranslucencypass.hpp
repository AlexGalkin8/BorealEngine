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
		const ForwardTranslucencyInputs& inputs, const GpuMeshCullingOutput* culling, uint64_t snapshot_version);
	void recordSubmission(FenceValue fence);

private:
	ForwardTranslucencyPass(IRenderDevice& render_device, const StaticMeshPipelines& pipelines,
		const StaticMeshPipelines& indirect_pipelines, const std::array<IBuffer*, kBackBufferCount>& lighting_buffers);

private:
	IRenderDevice& render_device_;
	StaticMeshPipelines pipelines_;
	StaticMeshPipelines indirect_pipelines_;
	std::vector<uint32_t> fallback_order_;
	uint64_t fallback_snapshot_version_ = 0;
	math::Vector3 fallback_sort_axis_{};
	std::array<IBuffer*, kBackBufferCount> lighting_buffers_;
	std::array<FenceValue, kBackBufferCount> lighting_fences_{};
	uint32_t lighting_slot_ = 0;
};

}  // namespace render
