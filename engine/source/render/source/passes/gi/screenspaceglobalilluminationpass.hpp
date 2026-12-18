#pragma once

#include "globalilluminationpass.hpp"

#include <engine/render/renderer.h>

#include <array>
#include <cstdint>
#include <memory>


namespace render {
class IPipelineState;
class IPipelineStateManager;
class IRenderDevice;


class ScreenSpaceGlobalIlluminationPass final : public IGlobalIlluminationPass
{
public:
	static std::unique_ptr<ScreenSpaceGlobalIlluminationPass> create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager);

	const ITexture& getOutput(bool raw) const override { return *(raw ? raw_indirect_lighting_ : indirect_lighting_[output_index_]); }
	void resize(uint32_t width, uint32_t height, FrameTargetResize& targets) override;
	void allocateHybridTargets(uint32_t width, uint32_t height, FrameTargetResize& targets) override;
	void invalidateHistory() override;
	void execute(const scene::Camera& camera, const GlobalIlluminationInputs& inputs, const math::Matrix4x4& previous_view_projection,
		const RenderPassSettings& passes, ELightingModel lighting_model) override;
	void clearOutput(bool raw) const override;
	void composite(ITexture& lighting_target, const ITexture* rsm_lighting, const ITexture* rsm_source_lighting, bool indirect_only) const override;

private:
	struct HistorySettings
	{
		EScreenSpaceNoisePattern noise_pattern;
		ELightingModel lighting_model;
		uint32_t ray_count;
		float trace_distance;
		bool hierarchical_trace;
		std::array<uint32_t, kMaxPointRsmLights> rsm_light_keys{};

		bool operator==(const HistorySettings&) const = default;
	};

	struct PipelineStates
	{
		IPipelineState& trace;
		IPipelineState& hybrid_trace;
		IPipelineState& filter;
		IPipelineState& temporal_filter;
		IPipelineState& composite;
		IPipelineState& hybrid_composite;
		IPipelineState& hybrid_indirect;
	};
	ScreenSpaceGlobalIlluminationPass(IRenderDevice& render_device, const PipelineStates& pipelines);

private:
	IRenderDevice& render_device_;
	PipelineStates pipelines_;
	ITexture* raw_indirect_lighting_ = nullptr;
	std::array<ITexture*, 2> indirect_lighting_{};
	std::array<ITexture*, 2> history_surface_{};
	ITexture* raw_rsm_lighting_ = nullptr;
	std::array<ITexture*, 2> rsm_lighting_{};
	HistorySettings history_settings_{};
	uint32_t output_index_ = 0;
	uint32_t sequence_frame_ = 0;
	bool history_valid_ = false;
};

}  // namespace render
