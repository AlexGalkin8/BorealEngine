#pragma once

#include "staticmeshdraw.hpp"


namespace render {

class IRenderDevice;


class DepthPrepass final
{
public:
	static std::unique_ptr<DepthPrepass> create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager);

	bool supportsGpuInstances() const { return gpu_instances_; }
	void record(MeshDrawSlice slice, ICommandList& command_list, ITexture& depth,
		std::span<const StaticMeshDraw> draws, const math::Matrix4x4& view_projection,
		const GpuMeshCullingOutput* gpu_meshes, const MeshLodView& lod_view);

private:
	DepthPrepass() = default;

	StaticMeshPipelines opaque_;
	StaticMeshPipelines masked_;
	StaticMeshPipelines foliage_;
	StaticMeshPipelines gpu_opaque_;
	StaticMeshPipelines gpu_masked_;
	bool gpu_instances_ = false;
};

}  // namespace render
