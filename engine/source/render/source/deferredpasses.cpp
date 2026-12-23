#include "deferredpasses.hpp"

#include "frametargetresize.hpp"
#include "pipelinejobs.hpp"
#include <engine/core/utility/log.h>
#include <chrono>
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
	const auto start = std::chrono::steady_clock::now();
	ForwardTranslucencyPass::Pipelines forward{};
	bool forward_ready = false;
	PipelineJobs jobs(device.getPipelineJobs());
	jobs.schedule("Geometry pipelines", [&] { geometry = Geometry::create(device, pipeline_state_manager); });
	jobs.schedule("Translucency pipelines", [&]
	{
		forward_ready = ForwardTranslucencyPass::preparePipelines(device, pipeline_state_manager, forward);
	});

	// Lighting and post-processing also allocate frame resources on the render owner.
	lighting = Lighting::create(device, pipeline_state_manager, settings);
	postprocess = PostprocessPass::create(device, pipeline_state_manager, settings.taa_implementation);
	jobs.wait();
	if (!geometry || !lighting || !forward_ready || !postprocess)
	{
		return false;
	}
	translucency = ForwardTranslucencyPass::create(device, forward);
	if (!translucency)
	{
		return false;
	}
	const std::chrono::duration<double, std::milli> elapsed = std::chrono::steady_clock::now() - start;
	LOG_INFO("PSO", "Deferred passes ready in {:.2f} ms", elapsed.count());
	return true;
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
