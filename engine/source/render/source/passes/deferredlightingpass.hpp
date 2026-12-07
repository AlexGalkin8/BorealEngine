#pragma once

#include "pointshadowpass.hpp"

#include <cstdint>
#include <memory>


namespace scene {
class Camera;
class Scene;
}  // namespace scene


namespace render {

class FrameTargetResize;
class IPipelineState;
class IPipelineStateManager;
class IRenderDevice;
class ITexture;
enum class EDebugRenderView : uint32_t;
enum class ELightingModel : uint32_t;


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

	void resize(uint32_t width, uint32_t height, FrameTargetResize& targets);
	void execute(const scene::Scene& scene, const scene::Camera& camera, ELightingModel lighting_model,
		const DeferredLightingInputs& inputs, ITexture& lighting_target, bool specular_anti_aliasing, bool output_specular,
		EDebugRenderView debug_view) const;

private:
	DeferredLightingPass(IRenderDevice& render_device, IPipelineState& pipeline_state, IPipelineState& reflection_pipeline_state);

private:
	IRenderDevice& render_device_;
	IPipelineState& pipeline_state_;
	IPipelineState& reflection_pipeline_state_;
	ITexture* specular_ibl_ = nullptr;
	ITexture* specular_response_ = nullptr;
};

}  // namespace render
