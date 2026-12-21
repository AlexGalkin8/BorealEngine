#include "deferredpasses.hpp"

#include "frametargetresize.hpp"
#include "interface/renderdevice.h"
#include "pipelinestatemanager.hpp"
#include "passes/forwardtranslucencypass.hpp"
#include "passes/lighting/ambientocclusion/ambientocclusion.hpp"
#include "passes/lighting/diffuse/indirectdiffuse.hpp"
#include "passes/lighting/direct/directlighting.hpp"
#include "passes/lighting/shadows/shadows.hpp"
#include "passes/lighting/specular/indirectspecular.hpp"
#include "passes/lighting/direct/deferredlightingpass.hpp"
#include "passes/depthprepass.hpp"
#include "passes/gbufferpass.hpp"
#include "passes/gpumeshcullingpass.hpp"
#include "passes/skypass.hpp"
#include "passes/postprocess/postprocesspass.hpp"
#include "raytracing/raytracingscene.hpp"
#include "passes/screenspacedepthpyramid.hpp"

#include <engine/render/renderer.h>


namespace render {

DeferredPasses::DeferredPasses() = default;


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

	ao = AmbientOcclusion::create(device, pipeline_state_manager, settings.ambient_occlusion);
	if (!ao)
	{
		return false;
	}
	direct_lighting = DirectLighting::create(device, pipeline_state_manager);
	if (!direct_lighting)
	{
		return false;
	}
	lighting = DeferredLightingPass::create(device, pipeline_state_manager);
	if (!lighting)
	{
		return false;
	}
	indirect_diffuse = IndirectDiffuse::create(device, pipeline_state_manager);
	if (!indirect_diffuse)
	{
		return false;
	}
	sky = ISkyPass::create(device, pipeline_state_manager);
	if (!sky)
	{
		return false;
	}
	indirect_specular = IndirectSpecular::create(device, pipeline_state_manager);
	if (!indirect_specular)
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
	shadows = Shadows::create(device, pipeline_state_manager);
	return shadows != nullptr;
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


// Resolve lazily created passes at notification time.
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
	visit(*shadows);
	visit(*ao);
	optional(ray_scene);
	visit(*indirect_diffuse);
	visit(*direct_lighting);
	visit(*lighting);
	visit(*sky);
	visit(*indirect_specular);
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
