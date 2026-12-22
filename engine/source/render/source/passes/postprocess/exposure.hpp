#pragma once

#include "interface/gpuresourcemanager.h"

#include <cstdint>
#include <memory>


namespace render {

struct FrameGraph;
class IPipelineState;
class IPipelineStateManager;
class IRenderDevice;
enum class EDebugRenderView : uint32_t;
struct PostprocessSettings;


struct ExposureFrame
{
	float multiplier = 1.0f;
	const ITexture* adapted = nullptr;
	bool debug_lighting = false;
};


class Exposure
{
public:
	static std::unique_ptr<Exposure> create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager);

	Exposure(const Exposure&) = delete;
	Exposure& operator=(const Exposure&) = delete;

	bool addPasses(FrameGraph& targets, const ITexture* temporal, const PostprocessSettings& settings,
		EDebugRenderView debug_view, float delta_seconds, ExposureFrame& frame);
	void invalidateHistory();

private:
	Exposure(IRenderDevice& render_device, IPipelineState& histogram_pipeline, IPipelineState& resolve_pipeline);

	IRenderDevice& render_device_;
	IPipelineState& histogram_pipeline_;
	IPipelineState& resolve_pipeline_;
	UniqueTexture first_exposure_;
	UniqueTexture second_exposure_;
	ITexture* current_exposure_ = nullptr;
};

}  // namespace render
