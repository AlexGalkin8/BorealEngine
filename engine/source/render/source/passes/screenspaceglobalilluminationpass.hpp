#pragma once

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


struct ScreenSpaceGlobalIlluminationInputs
{
	ITexture& depth;
	const ITexture& world_normal;
	const ITexture& opaque_lighting;
	const ITexture& base_color;
	const ITexture& material;
	const ITexture& geometric_normal;
	const ITexture& emissive;
	const ITexture& specular;
};


class ScreenSpaceGlobalIlluminationPass
{
public:
	static std::unique_ptr<ScreenSpaceGlobalIlluminationPass> create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager);

	const ITexture& getOutput() const { return *indirect_lighting_; }
	void resize(uint32_t width, uint32_t height, FrameTargetResize& targets);
	void execute(const scene::Camera& camera, const ScreenSpaceGlobalIlluminationInputs& inputs,
		EScreenSpaceNoisePattern noise_pattern, uint32_t ray_count) const;
	void clearOutput() const;
	void composite(ITexture& opaque_lighting) const;

private:
	ScreenSpaceGlobalIlluminationPass(IRenderDevice& render_device, IPipelineState& trace_pipeline_state, IPipelineState& filter_pipeline_state,
		IPipelineState& composite_pipeline_state);

private:
	IRenderDevice& render_device_;
	IPipelineState& trace_pipeline_state_;
	IPipelineState& filter_pipeline_state_;
	IPipelineState& composite_pipeline_state_;
	ITexture* raw_indirect_lighting_ = nullptr;
	ITexture* indirect_lighting_ = nullptr;
};

}  // namespace render
