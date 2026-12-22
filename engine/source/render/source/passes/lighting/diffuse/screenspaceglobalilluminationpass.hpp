#pragma once

#include "interface/gpuresourcemanager.h"

#include "globalilluminationpass.hpp"
#include "rendergraph/transientresourcepool.hpp"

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

	const ITexture& getOutput(bool raw) const override { return *(raw ? raw_indirect_lighting_ : indirect_lighting_[output_index_].get()); }
	void resize(uint32_t width, uint32_t height, FrameTargetResize& targets) override;
	void invalidateHistory() override;
	bool addPasses(GiGraph& gi, ELightingModel model) override;
	bool prepareTargets(const ITexture& lighting, bool needed) override;

private:
	void stageTargets(uint32_t width, uint32_t height, FrameTargetResize& targets, bool needed);

	struct HistorySettings
	{
		EScreenSpaceNoisePattern noise_pattern;
		ELightingModel lighting_model;
		uint32_t ray_count;
		float trace_distance;
		bool hierarchical_trace;

		bool operator==(const HistorySettings&) const = default;
	};

	struct PipelineStates
	{
		IPipelineState& trace;
		IPipelineState& filter;
		IPipelineState& temporal_filter;
		IPipelineState& composite;
	};
	ScreenSpaceGlobalIlluminationPass(IRenderDevice& render_device, const PipelineStates& pipelines);

private:
	IRenderDevice& render_device_;
	PipelineStates pipelines_;
	ITexture* raw_indirect_lighting_ = nullptr;
	std::array<UniqueTexture, 2> indirect_lighting_{};
	std::array<UniqueTexture, 2> history_surface_{};
	HistorySettings history_settings_{};
	uint32_t output_index_ = 0;
	uint32_t sequence_frame_ = 0;
	bool history_valid_ = false;
};

}  // namespace render
