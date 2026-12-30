#include "depthprepass.hpp"

#include "interface/commandlist.h"
#include "interface/renderdevice.h"
#include "pipelinestatemanager.hpp"

#include <engine/core/utility/profiler.h>


namespace render {

std::unique_ptr<DepthPrepass> DepthPrepass::create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager)
{
	std::unique_ptr<DepthPrepass> pass(new DepthPrepass());
	GraphicsPipelineDesc depth = makeStaticMeshPipelineDesc("geometry/depth_prepass");
	if (!createStaticMeshPipelines(pipeline_state_manager, depth, pass->opaque_) ||
		!createMaskedDepthPipelines(pipeline_state_manager, depth, pass->masked_) ||
		!createMaskedDepthPipelines(pipeline_state_manager, depth, pass->foliage_, true))
	{
		return nullptr;
	}

	if (render_device.getInfo().supports_wave_operations)
	{
		depth.shader_state.addDefine(L"BOREAL_GPU_MESH_INSTANCES", L"1");
		configureGpuMeshConstants(depth);
		depth.resource_layout_state[1] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 5, 2 } });
		GraphicsPipelineDesc indirect = depth;
		if (render_device.getInfo().supports_indirect_geometry_bindings)
		{
			configureIndirectMeshDraw(indirect);
		}
		pass->gpu_instances_ = createStaticMeshPipelines(pipeline_state_manager, indirect, pass->gpu_opaque_) &&
			createMaskedDepthPipelines(pipeline_state_manager, depth, pass->gpu_masked_, false, true);
	}
	return pass;
}


void DepthPrepass::record(MeshDrawSlice slice, ICommandList& command_list, ITexture& depth,
	std::span<const StaticMeshDraw> draws, const math::Matrix4x4& view_projection,
	const GpuMeshCullingOutput* gpu_meshes, const MeshLodView& lod_view)
{
	PROFILE_CPU("Depth prepass");
	command_list.setDepthStencil(depth);
	if (slice.index == 0) command_list.clearDepthStencil(depth);
	command_list.setFullscreenViewport(depth);
	if (gpu_meshes)
	{
		drawGpuMeshInstances(command_list, slice, *gpu_meshes, view_projection, gpu_opaque_, &gpu_masked_);
	}
	// Preserve the direct suffix after every GPU batch.
	if (gpu_meshes && slice.index + 1 != slice.count) return;
	drawStaticMeshDepth(command_list, gpu_meshes ? draws : slice.select(draws), view_projection, opaque_, masked_, foliage_, 0, &lod_view);
}

}  // namespace render
