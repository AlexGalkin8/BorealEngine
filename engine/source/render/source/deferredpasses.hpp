#pragma once

#include "passes/shadows/shadowdrawbatch.hpp"

#include <memory>


namespace render {

class FrameTargetResize;
class ForwardTranslucencyPass;
class IRenderDevice;
class IPipelineStateManager;
struct RenderSettings;
class ISkyPass;
class IAmbientOcclusionPass;
class DirectionalShadowPass;
class PointShadowPass;
class DepthPrepass;
class GBufferPass;
class GpuMeshCullingPass;
class PostprocessPass;
class DeferredLightingPass;
class IGlobalIlluminationPass;
class SoftwareGiPass;
class RadeonRaysScene;
class ScreenSpaceReflectionsPass;
class ScreenSpaceDepthPyramid;


// Passes own their state. The renderer controls execution order and supplies frame inputs.
struct DeferredPasses final
{
	explicit DeferredPasses(IRenderDevice& device);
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
	ShadowDrawBatch shadow_draws;
	std::unique_ptr<DirectionalShadowPass> directional_shadows;
	std::unique_ptr<PointShadowPass> point_shadows;
	std::unique_ptr<IAmbientOcclusionPass> ao;
	std::unique_ptr<RadeonRaysScene> ray_scene;
	std::unique_ptr<DeferredLightingPass> lighting;
	std::unique_ptr<IGlobalIlluminationPass> ssgi;
	std::unique_ptr<ScreenSpaceDepthPyramid> screen_depth;
	std::unique_ptr<ScreenSpaceDepthPyramid> occlusion_depth;
	std::unique_ptr<SoftwareGiPass> software_gi;
	std::unique_ptr<ISkyPass> sky;
	std::unique_ptr<ScreenSpaceReflectionsPass> ssr;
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
