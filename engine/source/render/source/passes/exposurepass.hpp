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

	const ITexture& execute(const ITexture& scene_color_hdr) const;

private:
	ExposurePass(IRenderDevice& render_device, IPipelineState& histogram_pipeline, IPipelineState& resolve_pipeline,
		ITexture& histogram, ITexture& target_ev);

private:
	IRenderDevice& render_device_;
	IPipelineState& histogram_pipeline_;
	IPipelineState& resolve_pipeline_;
	ITexture& histogram_;
	ITexture& target_ev_;
};

}  // namespace render
