#pragma once

#include "radeonraysblas.hpp"
#include "radeonrayscontext.hpp"

#include <unordered_map>
#include <utility>


namespace render {

struct RayTracingInstanceHitRemap;
struct RayTracingSurfaceUpdates;


class RadeonRaysTLAS final
{
public:
	struct SharedHierarchy
	{
		UniqueBuffer nodes;
		RadeonRaysBLAS::Shared blas;
		size_t transform_offset = 0;
		uint32_t top_node_count = 0;
		uint32_t max_entries = 0;
		uint32_t roots_per_blas = 0;
		uint32_t shared_node_bits = 0;
#ifndef BOREAL_DEPLOY
		BvhMemoryStats memory;
		UniqueBuffer alternate_readback;
		uint64_t alternate_fence = 0;
		uint32_t alternate_entry_count = 0;
		uint32_t alternate_node_count = 0;
#endif
	};

	struct Scene
	{
		Scene(RadeonRaysContext::Buffer scene, IBuffer& remap, IBuffer* primitives, uint32_t count)
			: handle(std::move(scene))
			, hit_remap(&remap)
			, primitive_remap(primitives)
			, instance_count(count)
		{
		}

		Scene(const Scene&) = delete;
		Scene& operator=(const Scene&) = delete;

		uint32_t getPrimitiveRemapCount() const;

		RadeonRaysContext::Buffer handle;
		IBuffer* hit_remap;
		IBuffer* primitive_remap;
		uint32_t instance_count;
		uint32_t first_world_instance = UINT32_MAX;
		std::unique_ptr<SharedHierarchy> hierarchy;
		bool ready = false;
	};

#ifndef BOREAL_DEPLOY
	RadeonRaysTLAS(D3D12RenderDevice& device, RadeonRaysContext& sdk, RadeonRaysResources& buffers, RadeonRaysBLAS& blas, RadeonRaysStats& counters);
	void fillStats(IBuffer& geometry, BvhStats& stats) const;
#else
	RadeonRaysTLAS(D3D12RenderDevice& device, RadeonRaysContext& sdk, RadeonRaysResources& buffers, RadeonRaysBLAS& blas);
#endif
	RadeonRaysTLAS(const RadeonRaysTLAS&) = delete;
	RadeonRaysTLAS& operator=(const RadeonRaysTLAS&) = delete;

	const Scene* find(IBuffer& geometry) const;
	bool buildScene(ICommandList& commands, std::span<const RayTracingInstance> instances, IBuffer& result,
		IBuffer& scratch, IBuffer& hit_remap, IBuffer* primitive_remap, uint32_t first_world_instance);
	bool updateWideScene(ICommandList& commands, IBuffer& scene, std::span<const RayTracingInstance> local_instances,
		std::span<const RayTracingInstanceHitRemap> remap, const RayTracingSurfaceUpdates* surfaces);
	void releaseScene(IBuffer& result);
	void remapSceneHits(D3D12CommandList& commands, const Scene& scene, IBuffer& hits, uint32_t count, size_t offset);
	void recordSubmission(uint64_t fence);

private:
	bool prepareTransformPipelines();
	void updateSurfaces(D3D12CommandList& commands, const RayTracingSurfaceUpdates& surfaces, std::span<const SharedBlasInstance> roots,
		std::span<const RayTracingInstanceHitRemap> remap);
	bool buildAlternateRoots(D3D12CommandList& commands, SharedHierarchy& hierarchy, uint32_t first_world_instance,
		uint64_t roots_address);
	void refitWideRoots(D3D12CommandList& commands, SharedHierarchy& hierarchy, uint32_t first_world_instance,
		uint64_t roots_address);
	bool allocateSharedHierarchy(SharedHierarchy& hierarchy, const RadeonRaysBLAS::Plan& plan, uint32_t first_world_instance);
	bool recordSharedScene(D3D12CommandList& commands, IBuffer& binary_arena, Scene& scene, RadeonRaysBLAS::Plan& plan);
	bool prepareSceneRemap();

	D3D12RenderDevice& device_;
	RadeonRaysContext& sdk_;
	RadeonRaysResources& buffers_;
	RadeonRaysBLAS& blas_;
#ifndef BOREAL_DEPLOY
	RadeonRaysStats& counters_;
#endif
	std::unordered_map<IBuffer*, Scene> scenes_;
	IPipelineState* scene_remap_pipeline_ = nullptr;
	IPipelineState* shared_wide_root_pipeline_ = nullptr;
	IPipelineState* shared_wide_refit_pipeline_ = nullptr;
	IPipelineState* surface_update_pipeline_ = nullptr;
};


}  // namespace render
