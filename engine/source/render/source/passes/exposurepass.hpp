#pragma once

#include <memory>


namespace render {

class IPipelineState;
class IPipelineStateManager;
class IRenderDevice;
class ITexture;


class ExposurePass
{
public:
	static std::unique_ptr<ExposurePass> create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager);
	~ExposurePass();

	const ITexture& execute(const ITexture& scene_color_hdr, float delta_seconds, float brighten_rate, float darken_rate);
	void invalidateHistory();

private:
	ExposurePass(IRenderDevice& render_device, IPipelineState& histogram_pipeline, IPipelineState& resolve_pipeline,
		ITexture& histogram, ITexture& first_exposure, ITexture& second_exposure);

private:
	IRenderDevice& render_device_;
	IPipelineState& histogram_pipeline_;
	IPipelineState& resolve_pipeline_;
	ITexture& histogram_;
	ITexture& first_exposure_;
	ITexture& second_exposure_;
	ITexture* current_exposure_ = nullptr;
};

}  // namespace render
