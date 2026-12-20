#pragma once

#include "staticmeshdraw.hpp"


namespace render {

class IRenderDevice;
struct RenderPassSettings;


struct GBufferTargets
{
	ITexture& depth;
	ITexture& base_color;
	ITexture& normal;
	ITexture& material;
	ITexture& motion;
	ITexture& geometric_normal;
	ITexture& emissive;
	ITexture& specular;
};


class GBufferPass final
{
public:
	static std::unique_ptr<GBufferPass> create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager);

	bool supportsGpuInstances() const { return gpu_instances_; }
	bool supportsBatching() const { return batching_; }
	void execute(const GBufferTargets& targets, std::span<const StaticMeshDraw> draws, const TerrainMeshes& terrain,
		const math::Matrix4x4& view_projection, const GpuMeshCullingOutput* gpu_meshes, const MeshMotionFrame& motion_frame,
		const MeshLodView& lod_view, const RenderPassSettings& passes);

private:
	struct Pipelines
	{
		StaticMeshPipelines meshes;
		StaticMeshPipelines foliage;
		StaticMeshPipelines terrain;
		StaticMeshPipelines gpu_meshes;
		StaticMeshPipelines batched;
	};

	explicit GBufferPass(IRenderDevice& render_device) : render_device_(render_device) {}

	IRenderDevice& render_device_;
	Pipelines equal_depth_;
	Pipelines write_depth_;
	bool gpu_instances_ = false;
	bool batching_ = false;
};

}  // namespace render
