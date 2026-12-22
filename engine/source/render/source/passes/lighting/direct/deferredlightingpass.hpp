#pragma once

#include "interface/gpuresourcemanager.h"

#include "interface/common.h"

#include <array>
#include <cstdint>
#include <memory>


namespace scene {
class Camera;
}  // namespace scene


namespace render {
struct FrameGraph;

class FrameTargetResize;
class IBuffer;
class ICommandList;
class IPipelineState;
class IPipelineStateManager;
class IRenderDevice;
class ITexture;
struct DirectLightingBindings;
enum class EDebugRenderView : uint32_t;
struct RenderPassSettings;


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
	const ITexture* sky_irradiance;
	const ITexture* specular_radiance;
	const ITexture* specular_brdf_lut;
	const DirectLightingBindings& direct;
	float diffuse_ibl_intensity;
};


class DeferredLightingPass
{
public:
	static std::unique_ptr<DeferredLightingPass> create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager);

	ITexture* getSpecularIbl() const { return specular_ibl_; }
	ITexture* getSpecularResponse() const { return specular_response_; }
	ITexture* getSsgiSourceLighting() const { return ssgi_source_lighting_; }

	void declareTargets(FrameGraph& targets, bool reflections, bool ssgi);
	void record(ICommandList& command_list, const scene::Camera& camera,
		const DeferredLightingInputs& inputs, ITexture& lighting_target, const RenderPassSettings& passes, EDebugRenderView debug_view);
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
	std::array<UniqueBuffer, kBackBufferCount> lighting_buffers_{};
	std::array<FenceValue, kBackBufferCount> lighting_fences_{};
	uint32_t lighting_slot_ = 0;
	bool used_this_frame_ = false;
	ITexture* specular_ibl_ = nullptr;
	ITexture* specular_response_ = nullptr;
	ITexture* ssgi_source_lighting_ = nullptr;
};

}  // namespace render
