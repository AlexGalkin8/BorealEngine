#include "ambientocclusionpass.hpp"


namespace render {

std::unique_ptr<IAmbientOcclusionPass> IAmbientOcclusionPass::create(
	IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager, EAmbientOcclusion implementation)
{
	return implementation == EAmbientOcclusion::kCompute
		? create<EAmbientOcclusion::kCompute>(render_device, pipeline_state_manager)
		: create<EAmbientOcclusion::kRaster>(render_device, pipeline_state_manager);
}

}  // namespace render
