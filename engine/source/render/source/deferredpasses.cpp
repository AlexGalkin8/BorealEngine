#include "deferredpasses.hpp"

#include "frametargetresize.hpp"
#include "interface/renderdevice.h"
#include "pipelinestatemanager.hpp"
#include "passes/forwardtranslucencypass.hpp"
#include "passes/deferredlightingpass.hpp"
#include "passes/depthprepass.hpp"
#include "passes/gbufferpass.hpp"
#include "passes/gpumeshcullingpass.hpp"
#include "passes/ambientocclusionpass.hpp"
#include "passes/shadows/directionalshadowpass.hpp"
#include "passes/shadows/pointshadowpass.hpp"
#include "passes/skypass.hpp"
#include "passes/postprocesspass.hpp"
#include "passes/gi/screenspaceglobalilluminationpass.hpp"
#include "passes/gi/softwaregipass.hpp"
#include "raytracing/raytracingscene.hpp"
#include "passes/screenspacereflectionspass.hpp"
#include "passes/screenspacedepthpyramid.hpp"

#include <engine/render/renderer.h>


namespace render {

DeferredPasses::DeferredPasses(IRenderDevice& device)
	: shadow_draws(device)
{}


DeferredPasses::~DeferredPasses() = default;


bool DeferredPasses::initialize(IRenderDevice& device, IPipelineStateManager& pipeline_state_manager, const RenderSettings& settings)
{
	depth = DepthPrepass::create(device, pipeline_state_manager);
	if (!depth)
	{
		return false;
	}
#ifndef BOREAL_DEPLOY
	GraphicsPipelineDesc picking_desc = makeStaticMeshPipelineDesc("depth_prepass");
	picking_desc.shader_state.addDefine(L"OBJECT_PICKING", L"1");
	picking_desc.output_merger_state.addRenderTarget(ETextureFormat::kR32_Float);
	picking_desc.output_merger_state.depth_stencil.depth_write = false;
	picking_desc.output_merger_state.depth_stencil.depth_func = EDepthFunc::kEqual;
	picking_desc.resource_layout_state[3] = RootParameter::makeConstants32Bits(2, 1, 0);
	if (!createMaskedDepthPipelines(pipeline_state_manager, picking_desc, picking))
	{
		return false;
	}
#endif

	gbuffer = GBufferPass::create(device, pipeline_state_manager);
	if (!gbuffer)
	{
		return false;
	}
	if (depth->supportsGpuInstances() && gbuffer->supportsGpuInstances())
	{
		mesh_culling = GpuMeshCullingPass::create(device, pipeline_state_manager);
	}

	ao = IAmbientOcclusionPass::create(device, pipeline_state_manager,
		settings.ambient_occlusion);
	if (!ao)
	{
		return false;
	}
	lighting = DeferredLightingPass::create(device, pipeline_state_manager);
	if (!lighting)
	{
		return false;
	}
	ssgi = ScreenSpaceGlobalIlluminationPass::create(device, pipeline_state_manager);
	if (!ssgi)
	{
		return false;
	}
	sky = ISkyPass::create(device, pipeline_state_manager);
	if (!sky)
	{
		return false;
	}
	ssr = ScreenSpaceReflectionsPass::create(device, pipeline_state_manager);
	if (!ssr)
	{
		return false;
	}
	translucency = ForwardTranslucencyPass::create(device, pipeline_state_manager);
	if (!translucency)
	{
		return false;
	}
	postprocess = PostprocessPass::create(device, pipeline_state_manager, settings.taa_implementation);
	if (!postprocess)
	{
		return false;
	}
	directional_shadows = DirectionalShadowPass::create(device, pipeline_state_manager);
	if (!directional_shadows)
	{
		return false;
	}
	point_shadows = PointShadowPass::create(device, pipeline_state_manager);
	if (!point_shadows)
	{
		return false;
	}
	return true;
}


ScreenSpaceDepthPyramid* DeferredPasses::getDepthPyramid(IRenderDevice& device, bool occlusion)
{
	auto& pyramid = occlusion ? occlusion_depth : screen_depth;
	bool& initialized = occlusion ? occlusion_depth_initialized_ : screen_depth_initialized_;
	if (!initialized)
	{
		pyramid = ScreenSpaceDepthPyramid::create(device, occlusion);
		initialized = true;
	}
	return pyramid.get();
}


// Resolve optional and replaceable passes at notification time. Never cache pointers across AO switches.
template<typename Visitor>
void DeferredPasses::forEach(Visitor visit)
{
	const auto optional = [&](auto& pass)
	{
		if (pass)
		{
			visit(*pass);
		}
	};
	optional(screen_depth);
	optional(occlusion_depth);
	optional(mesh_culling);
	visit(*depth);
	visit(*gbuffer);
	visit(shadow_draws);
	visit(*directional_shadows);
	visit(*point_shadows);
	visit(*ao);
	optional(ray_scene);
	optional(software_gi);
	visit(*lighting);
	visit(*ssgi);
	visit(*sky);
	visit(*ssr);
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
	postprocess->invalidateTaaHistory();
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
