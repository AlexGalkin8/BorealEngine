#pragma once

#include "pointshadowpass.hpp"
#include "interface/common.h"

#include <array>
#include <cstdint>
#include <memory>
#include <vector>


namespace scene {
class Camera;
class Scene;
}  // namespace scene


namespace render {

class FrameTargetResize;
class IBuffer;
class IPipelineState;
class IPipelineStateManager;
class IRenderDevice;
class ITexture;
enum class EDebugRenderView : uint32_t;
enum class ELightingModel : uint32_t;
struct RenderPassSettings;
struct PointLightConstants;


struct DeferredLightingInputs
{
	ITexture& depth;
	const ITexture& albedo;
	const ITexture& world_normal;
	const ITexture& material;
	const ITexture& geometric_normal;
	const ITexture& emissive;
	const ITexture& specular;
	const ITexture& ambient_occlusion;
	const ITexture& shadow_visibility;
	const ITexture& white_fallback;
	const ITexture& black_cube_fallback;
	const ITexture* diffuse_irradiance;
	const ITexture* specular_radiance;
	const ITexture* specular_brdf_lut;
	const PointShadowMaps& point_shadow_maps;
};


class DeferredLightingPass
{
public:
	static std::unique_ptr<DeferredLightingPass> create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager);

	const ITexture& getSpecularIbl() const { return *specular_ibl_; }
	const ITexture& getSpecularResponse() const { return *specular_response_; }
	const ITexture& getSsgiSourceLighting() const { return *ssgi_source_lighting_; }

	void resize(uint32_t width, uint32_t height, FrameTargetResize& targets);
	void execute(const scene::Scene& scene, const scene::Camera& camera, ELightingModel lighting_model,
		const DeferredLightingInputs& inputs, ITexture& lighting_target, const RenderPassSettings& passes, bool output_specular,
		bool output_ssgi_source, EDebugRenderView debug_view);
	void recordSubmission(FenceValue fence);
	~DeferredLightingPass();

private:
	struct PipelineStates
	{
		IPipelineState& lighting;
		IPipelineState& lighting_ssgi;
		IPipelineState& reflection;
		IPipelineState& reflection_ssgi;
	};

	DeferredLightingPass(IRenderDevice& render_device, const PipelineStates& pipelines);

private:
	IRenderDevice& render_device_;
	PipelineStates pipelines_;
	std::array<IBuffer*, kBackBufferCount> lighting_buffers_{};
	std::array<IBuffer*, kBackBufferCount> point_light_buffers_{};
	std::array<IBuffer*, kBackBufferCount> point_tile_buffers_{};
	std::vector<PointLightConstants> point_lights_;
	std::vector<PointLightConstants> uploaded_point_lights_;
	std::vector<uint32_t> point_tile_masks_;
	std::array<FenceValue, kBackBufferCount> lighting_fences_{};
	std::array<FenceValue, kBackBufferCount> point_light_fences_{};
	uint32_t lighting_slot_ = 0;
	uint32_t point_light_slot_ = 0;
	ITexture* specular_ibl_ = nullptr;
	ITexture* specular_response_ = nullptr;
	ITexture* ssgi_source_lighting_ = nullptr;
};

}  // namespace render
