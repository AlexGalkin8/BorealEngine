#pragma once

#include "passes/depthpyramids.hpp"
#include "interface/common.h"

#include <memory>


namespace render {

class FrameTargetResize;
class ForwardTranslucencyPass;
class IRenderDevice;
class IPipelineStateManager;
struct RenderSettings;
class Geometry;
class Lighting;
class PostprocessPass;


// Passes own their state. The renderer controls execution order and supplies frame inputs.
struct DeferredPasses final
{
	explicit DeferredPasses(IRenderDevice& device);
	~DeferredPasses();

	bool initialize(IRenderDevice& device, IPipelineStateManager& pipeline_state_manager, const RenderSettings& settings);
	void resize(uint32_t width, uint32_t height, FrameTargetResize& targets);
	void invalidateMotionHistory();
	void recordSubmission(FenceValue fence);

public:
	DepthPyramids depth_pyramids;
	std::unique_ptr<Geometry> geometry;
	std::unique_ptr<Lighting> lighting;
	std::unique_ptr<ForwardTranslucencyPass> translucency;
	std::unique_ptr<PostprocessPass> postprocess;

private:
	template<typename Visitor>
	void forEach(Visitor visit);
};

}  // namespace render
