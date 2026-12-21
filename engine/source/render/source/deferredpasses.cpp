#include "deferredpasses.hpp"

#include "frametargetresize.hpp"
#include "interface/renderdevice.h"
#include "passes/geometry/forwardtranslucencypass.hpp"
#include "passes/geometry/geometry.hpp"
#include "passes/lighting/lighting.hpp"
#include "passes/postprocess/postprocesspass.hpp"

#include <engine/render/renderer.h>


namespace render {

DeferredPasses::DeferredPasses(IRenderDevice& device)
	: depth_pyramids(device)
{}


DeferredPasses::~DeferredPasses() = default;


bool DeferredPasses::initialize(IRenderDevice& device, IPipelineStateManager& pipeline_state_manager, const RenderSettings& settings)
{
	geometry = Geometry::create(device, pipeline_state_manager);
	if (!geometry)
	{
		return false;
	}

	lighting = Lighting::create(device, pipeline_state_manager, settings);
	if (!lighting)
	{
		return false;
	}
	translucency = ForwardTranslucencyPass::create(device, pipeline_state_manager);
	if (!translucency)
	{
		return false;
	}
	postprocess = PostprocessPass::create(device, pipeline_state_manager, settings.taa_implementation);
	return postprocess != nullptr;
}


template<typename Visitor>
void DeferredPasses::forEach(Visitor visit)
{
	visit(depth_pyramids);
	visit(*geometry);
	visit(*lighting);
	visit(*translucency);
	visit(*postprocess);
}


void DeferredPasses::resize(uint32_t width, uint32_t height, FrameTargetResize& targets)
{
	forEach([&](auto& pass)
	{
		if constexpr (requires { pass.resize(width, height, targets); })
		{
			pass.resize(width, height, targets);
		}
	});
}


void DeferredPasses::invalidateMotionHistory()
{
	// Exposure has its own reset policy and survives camera cuts.
	postprocess->antiAliasing().invalidateTaaHistory();
	forEach([](auto& pass)
	{
		if constexpr (requires { pass.invalidateHistory(); })
		{
			pass.invalidateHistory();
		}
	});
}


void DeferredPasses::recordSubmission(FenceValue fence)
{
	forEach([fence](auto& pass)
	{
		if constexpr (requires { pass.recordSubmission(fence); })
		{
			pass.recordSubmission(fence);
		}
	});
}

}  // namespace render
