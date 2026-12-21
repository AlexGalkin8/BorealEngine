#pragma once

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
class DepthPrepass;
class GBufferPass;
class GpuMeshCullingPass;
class PostprocessPass;
class IndirectDiffuse;
class DirectLighting;
class DeferredLightingPass;
class RayTracingScene;
class IndirectSpecular;
class ScreenSpaceDepthPyramid;


// Passes own their state. The renderer controls execution order and supplies frame inputs.
struct DeferredPasses final
{
	DeferredPasses();
	~DeferredPasses();

	bool initialize(IRenderDevice& device, IPipelineStateManager& pipeline_state_manager, const RenderSettings& settings);
	ScreenSpaceDepthPyramid* getDepthPyramid(IRenderDevice& device, bool occlusion);
	void resize(uint32_t width, uint32_t height, FrameTargetResize& targets);
	void invalidateMotionHistory();
	void recordSubmission(FenceValue fence);

public:
	std::unique_ptr<GpuMeshCullingPass> mesh_culling;
	std::unique_ptr<DepthPrepass> depth;
	std::unique_ptr<GBufferPass> gbuffer;
	std::unique_ptr<Shadows> shadows;
	std::unique_ptr<AmbientOcclusion> ao;
	std::unique_ptr<RayTracingScene> ray_scene;
	std::unique_ptr<IndirectDiffuse> indirect_diffuse;
	std::unique_ptr<DirectLighting> direct_lighting;
	std::unique_ptr<DeferredLightingPass> lighting;
	std::unique_ptr<ScreenSpaceDepthPyramid> screen_depth;
	std::unique_ptr<ScreenSpaceDepthPyramid> occlusion_depth;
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

private:
	bool screen_depth_initialized_ = false;
	bool occlusion_depth_initialized_ = false;
};

}  // namespace render
