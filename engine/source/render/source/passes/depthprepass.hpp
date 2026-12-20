#pragma once

#include "staticmeshdraw.hpp"


namespace render {

class IRenderDevice;


class DepthPrepass final
{
public:
	static std::unique_ptr<DepthPrepass> create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager);

	bool supportsGpuInstances() const { return gpu_instances_; }
	void execute(ITexture& depth, std::span<const StaticMeshDraw> draws, const math::Matrix4x4& view_projection,
		const GpuMeshCullingOutput* gpu_meshes, const MeshLodView& lod_view);

private:
	explicit DepthPrepass(IRenderDevice& render_device) : render_device_(render_device) {}

	IRenderDevice& render_device_;
	StaticMeshPipelines opaque_;
	StaticMeshPipelines masked_;
	StaticMeshPipelines foliage_;
	StaticMeshPipelines gpu_opaque_;
	StaticMeshPipelines gpu_masked_;
	bool gpu_instances_ = false;
};

}  // namespace render
