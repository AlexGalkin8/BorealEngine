#include "ambientocclusionpass.hpp"


namespace render {

std::unique_ptr<IAmbientOcclusionPass> IAmbientOcclusionPass::create(
	IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager, EAmbientOcclusion implementation)
{
	switch (implementation)
	{
	case EAmbientOcclusion::kRaster: return create<EAmbientOcclusion::kRaster>(render_device, pipeline_state_manager);
	case EAmbientOcclusion::kCompute: return create<EAmbientOcclusion::kCompute>(render_device, pipeline_state_manager);
	case EAmbientOcclusion::kXeGtao: return create<EAmbientOcclusion::kXeGtao>(render_device, pipeline_state_manager);
	}
	return nullptr;
}

}  // namespace render
