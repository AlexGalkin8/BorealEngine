#pragma once

#include "culling/gpumeshcullingpass.hpp"

#include <memory>
#include <optional>


namespace render {

class DepthPrepass;
class GBufferPass;
class MeshDecalPass;
struct FrameContext;
struct FrameGraph;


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

	bool addPasses(FrameGraph& graph, const FrameContext& inputs, GeometryFrame& frame);
	void recordSubmission(FenceValue fence);

#ifndef BOREAL_DEPLOY
	bool supportsGpuCulling() const { return mesh_culling_ != nullptr; }
	std::optional<GpuMeshCullingStats> getCullingStats() const;
#endif

private:
	Geometry(std::unique_ptr<DepthPrepass> depth, std::unique_ptr<GBufferPass> gbuffer,
		std::unique_ptr<GpuMeshCullingPass> mesh_culling, std::unique_ptr<MeshDecalPass> decals);

	std::unique_ptr<DepthPrepass> depth_;
	std::unique_ptr<GBufferPass> gbuffer_;
	std::unique_ptr<GpuMeshCullingPass> mesh_culling_;
	std::unique_ptr<MeshDecalPass> decals_;
};

}  // namespace render
