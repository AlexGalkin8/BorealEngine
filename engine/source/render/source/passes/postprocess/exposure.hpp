#pragma once

#include <cstdint>
#include <memory>


namespace render {

class IPipelineState;
class IPipelineStateManager;
class IRenderDevice;
class ITexture;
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
	~Exposure();

	Exposure(const Exposure&) = delete;
	Exposure& operator=(const Exposure&) = delete;

	ExposureFrame prepare(const ITexture& color_hdr, const PostprocessSettings& settings, EDebugRenderView debug_view,
		bool taa_debug, float delta_seconds);
	void invalidateHistory();

private:
	Exposure(IRenderDevice& render_device, IPipelineState& histogram_pipeline, IPipelineState& resolve_pipeline,
		ITexture& histogram, ITexture& first_exposure, ITexture& second_exposure);

	const ITexture& meter(const ITexture& scene_color_hdr, float delta_seconds, float brighten_rate, float darken_rate);

	IRenderDevice& render_device_;
	IPipelineState& histogram_pipeline_;
	IPipelineState& resolve_pipeline_;
	ITexture& histogram_;
	ITexture& first_exposure_;
	ITexture& second_exposure_;
	ITexture* current_exposure_ = nullptr;
};

}  // namespace render
