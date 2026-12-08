#pragma once

#include <engine/math/matrix.h>

#include <array>
#include <cstdint>
#include <memory>


namespace scene {
class Camera;
}  // namespace scene


namespace render {
enum class ELightingModel : uint32_t;
enum class EScreenSpaceNoisePattern : uint32_t;
class FrameTargetResize;
class IPipelineState;
class IPipelineStateManager;
class IRenderDevice;
class ITexture;
struct RenderPassSettings;


struct ScreenSpaceGlobalIlluminationInputs
{
	ITexture& depth;
	const ITexture& world_normal;
	const ITexture& source_lighting;
	const ITexture& base_color;
	const ITexture& material;
	const ITexture& geometric_normal;
	const ITexture& emissive;
	const ITexture& specular;
	const ITexture& motion_vectors;
};


class ScreenSpaceGlobalIlluminationPass
{
public:
	static std::unique_ptr<ScreenSpaceGlobalIlluminationPass> create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager);

	const ITexture& getOutput(bool raw) const { return *(raw ? raw_indirect_lighting_ : indirect_lighting_[output_index_]); }
	void resize(uint32_t width, uint32_t height, FrameTargetResize& targets);
	void invalidateHistory();
	void execute(const scene::Camera& camera, const ScreenSpaceGlobalIlluminationInputs& inputs, const math::Matrix4x4& previous_view_projection,
		const RenderPassSettings& passes, ELightingModel lighting_model);
	void clearOutput(bool raw) const;
	void composite(ITexture& opaque_lighting) const;

private:
	struct HistorySettings
	{
		EScreenSpaceNoisePattern noise_pattern;
		ELightingModel lighting_model;
		uint32_t ray_count;
		float trace_distance;

		bool operator==(const HistorySettings&) const = default;
	};

	ScreenSpaceGlobalIlluminationPass(IRenderDevice& render_device, IPipelineState& trace_pipeline_state, IPipelineState& filter_pipeline_state,
		IPipelineState& temporal_filter_pipeline_state, IPipelineState& composite_pipeline_state);

private:
	IRenderDevice& render_device_;
	IPipelineState& trace_pipeline_state_;
	IPipelineState& filter_pipeline_state_;
	IPipelineState& temporal_filter_pipeline_state_;
	IPipelineState& composite_pipeline_state_;
	ITexture* raw_indirect_lighting_ = nullptr;
	std::array<ITexture*, 2> indirect_lighting_{};
	std::array<ITexture*, 2> history_surface_{};
	HistorySettings history_settings_{};
	uint32_t output_index_ = 0;
	uint32_t sequence_frame_ = 0;
	bool history_valid_ = false;
};

}  // namespace render
