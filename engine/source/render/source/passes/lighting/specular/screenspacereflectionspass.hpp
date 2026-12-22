#pragma once

#include "interface/gpuresourcemanager.h"

#include <cstdint>
#include <memory>


namespace scene {
class Camera;
}  // namespace scene


namespace render {

enum class EScreenSpaceNoisePattern : uint32_t;
class FrameTargetResize;
class IPipelineState;
class IPipelineStateManager;
class IRenderDevice;
class ITexture;

enum class EReflectionCompositeOutput : uint32_t
{
	kSceneColor,
	kSources,
	kSoftwareSpecular,
};


struct ScreenSpaceReflectionsInputs
{
	ITexture& depth;
	const ITexture& world_normal;
	const ITexture& material;
	const ITexture* depth_pyramid = nullptr;
	const ITexture* geometric_normal = nullptr;
};


class ScreenSpaceReflectionsPass
{
public:
	static std::unique_ptr<ScreenSpaceReflectionsPass> create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager);

	const ITexture& getHitTexture() const { return *hit_texture_; }

	bool prepareTargets(const ITexture& lighting, bool trace, bool composite);
	void resize(uint32_t width, uint32_t height, FrameTargetResize& targets);
	bool execute(const scene::Camera& camera, const ScreenSpaceReflectionsInputs& inputs,
		float max_trace_distance, EScreenSpaceNoisePattern noise_pattern, uint32_t step_count) const;
	ITexture& composite(const ITexture& opaque_hdr, const ITexture& specular_ibl, const ITexture& specular_response,
		const ITexture* software_specular, bool use_ssr, bool software_contains_ssr, EReflectionCompositeOutput output_mode) const;

private:
	void stageTargets(uint32_t width, uint32_t height, FrameTargetResize& targets, bool trace, bool composite);
	ScreenSpaceReflectionsPass(IRenderDevice& render_device, IPipelineState& pipeline_state, IPipelineState& composite_pipeline_state);

private:
	IRenderDevice& render_device_;
	IPipelineState& pipeline_state_;
	IPipelineState& composite_pipeline_state_;
	UniqueTexture composited_color_;
	UniqueTexture hit_texture_;
};

}  // namespace render
