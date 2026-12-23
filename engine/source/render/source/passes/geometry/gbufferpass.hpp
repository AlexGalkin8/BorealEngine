#pragma once

#include "staticmeshdraw.hpp"


namespace render {

class IRenderDevice;
struct GeometrySettings;
struct GBufferTargets;


class GBufferPass final
{
public:
	static std::unique_ptr<GBufferPass> create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager);

	bool supportsGpuInstances() const { return gpu_instances_; }
	bool supportsBatching() const { return batching_; }
	void record(MeshDrawSlice slice, ICommandList& commands, const GBufferTargets& targets,
		std::span<const StaticMeshDraw> draws, const TerrainMeshes& terrain,
		const math::Matrix4x4& view_projection, const GpuMeshCullingOutput* gpu_meshes, const MeshMotionFrame& motion_frame,
		const MeshLodView& lod_view, const GeometrySettings& geometry);

private:
	struct Pipelines
	{
		StaticMeshPipelines meshes;
		StaticMeshPipelines foliage;
		StaticMeshPipelines terrain;
		StaticMeshPipelines gpu_meshes;
		StaticMeshPipelines batched;
	};

	GBufferPass() = default;

	Pipelines equal_depth_;
	Pipelines write_depth_;
	bool gpu_instances_ = false;
	bool batching_ = false;
};

}  // namespace render
