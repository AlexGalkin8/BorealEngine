#pragma once

#include "culling/gpumeshcullingpass.hpp"

#include <memory>
#include <optional>
#include <span>


namespace scene { class Camera; }


namespace render {

class DepthPrepass;
class GBufferPass;
class ScreenSpaceDepthPyramid;
struct GBufferTargets;
struct GeometrySettings;


struct GeometryInputs
{
	const scene::Camera& camera;
	const GeometrySettings& settings;
	const GBufferTargets& gbuffer;
	const StaticMeshDrawLists& draws;
	const TerrainMeshes& terrain;
	const MeshMotionFrame& motion;
	const ITexture& fallback_depth;
	size_t opaque_mesh_count;
	uint64_t snapshot_version;
	uint64_t instance_version;
	std::span<const StaticMeshTransformUpdate> transform_updates;
};


// The GPU output borrows draw ranges and buffers used again by shadows and translucency.
struct GeometryFrame
{
	MeshLodView lod_view{};
	bool use_gpu_culling = false;
	std::optional<GpuMeshCullingOutput> culling;

	const GpuMeshCullingOutput* gpuMeshes() const { return culling ? &*culling : nullptr; }
};


class Geometry final
{
public:
	static std::unique_ptr<Geometry> create(IRenderDevice& device, IPipelineStateManager& pipelines);
	~Geometry();

	void execute(const GeometryInputs& inputs, GeometryFrame& frame);
	void recordSubmission(FenceValue fence);

#ifndef BOREAL_DEPLOY
	bool supportsGpuCulling() const { return mesh_culling_ != nullptr; }
	std::optional<GpuMeshCullingStats> getCullingStats() const;
#endif

private:
	Geometry(IRenderDevice& device, std::unique_ptr<DepthPrepass> depth, std::unique_ptr<GBufferPass> gbuffer,
		std::unique_ptr<GpuMeshCullingPass> mesh_culling);

	const ITexture* buildOcclusionDepth(ITexture& depth);

	IRenderDevice& device_;
	std::unique_ptr<DepthPrepass> depth_;
	std::unique_ptr<GBufferPass> gbuffer_;
	std::unique_ptr<GpuMeshCullingPass> mesh_culling_;
	std::unique_ptr<ScreenSpaceDepthPyramid> occlusion_depth_;
	bool occlusion_initialized_ = false;
};

}  // namespace render
