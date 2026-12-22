#pragma once

#include "interface/gpuresourcemanager.h"

#include <cstdint>
#include <memory>


namespace scene {
class Camera;
}  // namespace scene


namespace render {
struct FrameGraph;

enum class EScreenSpaceNoisePattern : uint32_t;
class FrameTargetResize;
class IPipelineState;
class IPipelineStateManager;
class ICommandList;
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

	void declareTargets(FrameGraph& targets, bool trace, bool composite);
	bool record(ICommandList& commands, const scene::Camera& camera, const ScreenSpaceReflectionsInputs& inputs,
		float max_trace_distance, EScreenSpaceNoisePattern noise_pattern, uint32_t step_count) const;
	ITexture& composite(ICommandList& commands, const ITexture& opaque_hdr, const ITexture& specular_ibl, const ITexture& specular_response,
		const ITexture* software_specular, bool use_ssr, bool software_contains_ssr, EReflectionCompositeOutput output_mode) const;

private:
	ScreenSpaceReflectionsPass(IRenderDevice& render_device, IPipelineState& pipeline_state, IPipelineState& composite_pipeline_state);

private:
	IRenderDevice& render_device_;
	IPipelineState& pipeline_state_;
	IPipelineState& composite_pipeline_state_;
	ITexture* composited_color_ = nullptr;
	ITexture* hit_texture_ = nullptr;
};

}  // namespace render
