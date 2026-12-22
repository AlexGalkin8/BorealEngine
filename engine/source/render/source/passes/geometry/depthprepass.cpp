#include "depthprepass.hpp"

#include "interface/commandlist.h"
#include "interface/renderdevice.h"
#include "pipelinestatemanager.hpp"

#include <engine/core/utility/profiler.h>


namespace render {

std::unique_ptr<DepthPrepass> DepthPrepass::create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager)
{
	std::unique_ptr<DepthPrepass> pass(new DepthPrepass(render_device));
	GraphicsPipelineDesc depth = makeStaticMeshPipelineDesc("depth_prepass");
	if (!createStaticMeshPipelines(pipeline_state_manager, depth, pass->opaque_) ||
		!createMaskedDepthPipelines(pipeline_state_manager, depth, pass->masked_) ||
		!createMaskedDepthPipelines(pipeline_state_manager, depth, pass->foliage_, true))
	{
		return nullptr;
	}

	if (render_device.getInfo().supports_wave_operations)
	{
		configureGpuMeshConstants(depth);
		depth.resource_layout_state[1] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 5, 2 } });
		GraphicsPipelineDesc indirect = depth;
		configureIndirectMeshDraw(indirect);
		pass->gpu_instances_ = createStaticMeshPipelines(pipeline_state_manager, indirect, pass->gpu_opaque_) &&
			createMaskedDepthPipelines(pipeline_state_manager, depth, pass->gpu_masked_, false, true);
	}
	return pass;
}


void DepthPrepass::execute(ITexture& depth, std::span<const StaticMeshDraw> draws, const math::Matrix4x4& view_projection,
	const GpuMeshCullingOutput* gpu_meshes, const MeshLodView& lod_view)
{
	PROFILE_CPU("Depth prepass");
	ICommandList& command_list = render_device_.acquireCommandList(ECommandListType::kDirect, "Depth prepass");
	command_list.requireTextureState(depth, EResourceState::kDepthWrite);
	command_list.setDepthStencil(depth);
	command_list.clearDepthStencil(depth);
	command_list.setFullscreenViewport(depth);
	if (gpu_meshes)
	{
		drawGpuMeshInstances(command_list, *gpu_meshes, view_projection, gpu_opaque_, &gpu_masked_);
	}
	drawStaticMeshDepth(command_list, draws, view_projection, opaque_, masked_, foliage_, 0, &lod_view);
	render_device_.submitCommandList(command_list);
}

}  // namespace render
