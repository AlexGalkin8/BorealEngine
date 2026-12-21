#pragma once

#include "passes/depthpyramids.hpp"
#include "staticmeshdraw.hpp"
#include "interface/common.h"

#include <memory>


namespace render {

class FrameTargetResize;
class ForwardTranslucencyPass;
class IRenderDevice;
class IPipelineStateManager;
struct RenderSettings;
class ISkyPass;
class AmbientOcclusion;
class Shadows;
class Geometry;
class PostprocessPass;
class IndirectDiffuse;
class DirectLighting;
class DeferredLightingPass;
class RayTracingScene;
class IndirectSpecular;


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
	std::unique_ptr<Shadows> shadows;
	std::unique_ptr<AmbientOcclusion> ao;
	std::unique_ptr<RayTracingScene> ray_scene;
	std::unique_ptr<IndirectDiffuse> indirect_diffuse;
	std::unique_ptr<DirectLighting> direct_lighting;
	std::unique_ptr<DeferredLightingPass> lighting;
	std::unique_ptr<ISkyPass> sky;
	std::unique_ptr<IndirectSpecular> indirect_specular;
	std::unique_ptr<ForwardTranslucencyPass> translucency;
	std::unique_ptr<PostprocessPass> postprocess;
#ifndef BOREAL_DEPLOY
	StaticMeshPipelines picking;
#endif

private:
	template<typename Visitor>
	void forEach(Visitor visit);
};

}  // namespace render
