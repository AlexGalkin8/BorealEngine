#pragma once

#include "radeonraysresources.hpp"

#include <engine/render/raytracestats.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>


namespace render {

class D3D12CommandList;
class D3D12RenderDevice;
class D3D12WideBvh;
class ICommandList;
class IPipelineState;
class RadeonRaysContext;
class RadeonRaysStats;
struct RayTracingInstance;


// GPU layout shared by wide traversal, alternate TLAS roots and transform updates.
struct SharedBlasInstance
{
	uint32_t geometry_index;
	uint32_t node_offset;
	uint32_t triangle_offset;
	uint32_t triangle_count;
	float world[3][4];
};

static_assert(sizeof(SharedBlasInstance) == 64);

struct SharedWideGeometry
{
	uint32_t node_offset;
	uint32_t triangle_offset;
	uint32_t triangle_count;
	uint32_t root_address;
	float bounds_min[3];
	uint32_t padding0;
	float bounds_max[3];
	uint32_t padding1;
};

static_assert(sizeof(SharedWideGeometry) == 48);


class RadeonRaysBLAS final
{
public:
	static constexpr size_t kNodeStride = 64;
	static constexpr size_t kAlignment = 256;
	static constexpr uint32_t kMaxEntries = 2048;

	struct Plan
	{
		std::vector<SharedBlasInstance> roots;
		std::vector<SharedWideGeometry> geometries;
		std::vector<size_t> binary_offsets;
		uint32_t shared_node_bits = 0;
		uint32_t max_triangles = 0;
		uint32_t wide_node_capacity = 0;
		uint32_t triangle_capacity = 0;
	};

	// Owned by the registered scene, including partially recorded builds.
	struct Shared
	{
		RadeonRaysResources::Buffer arena;
		RadeonRaysResources::Buffer geometries;
		RadeonRaysResources::Buffer roots;
		size_t triangle_offset = 0;
		std::vector<SharedBlasInstance> instances;

#ifndef BOREAL_DEPLOY
		void fillStats(BvhStats& stats) const;
#endif

	private:
		friend class RadeonRaysBLAS;
		RadeonRaysResources::Buffer counts_readback;
		FenceValue counts_fence = 0;
		std::vector<SharedWideGeometry> build_geometries;
		std::vector<uint32_t> node_counts;
		FenceValue compaction_attempt_fence = 0;
#ifndef BOREAL_DEPLOY
		BvhMemoryStats memory;
		uint64_t record_capacity = 0;
		std::optional<uint32_t> nodes;
		std::optional<uint32_t> leaves;
#endif
	};

#ifndef BOREAL_DEPLOY
	RadeonRaysBLAS(D3D12RenderDevice& device, RadeonRaysContext& sdk, RadeonRaysResources& buffers, RadeonRaysStats& counters);
#else
	RadeonRaysBLAS(D3D12RenderDevice& device, RadeonRaysContext& sdk, RadeonRaysResources& buffers);
#endif

	bool getBuildSizes(IBuffer& vertices, IBuffer& indices, uint32_t vertex_count, uint32_t triangle_count,
		size_t& result, size_t& scratch) const;
	bool build(ICommandList& commands, IBuffer& vertices, IBuffer& indices, uint32_t vertex_count,
		uint32_t triangle_count, IBuffer& result, IBuffer& scratch, size_t result_offset);
	bool copyGeometry(ICommandList& commands, IBuffer& source, size_t source_offset, IBuffer& destination,
		size_t destination_offset, size_t size);
	std::unique_ptr<D3D12WideBvh> buildWide(ICommandList& commands, IBuffer& geometry, uint32_t triangles, uint32_t leaf_triangles);

	static bool canBuildShared(size_t instance_count, uint32_t max_triangles_per_blas);
	static bool planShared(std::span<const RayTracingInstance> instances, uint32_t first_world_instance, Plan& plan);
	bool prepareShared();
	// Leaves the shared buffers in shader-resource state for the TLAS builder.
	bool buildShared(D3D12CommandList& commands, IBuffer& binary_arena, Shared& result, Plan& plan);
	void recordSubmission(Shared& hierarchy, FenceValue fence);
	void tryCompact(D3D12CommandList& commands, Shared& hierarchy);

private:
	struct WideBuildScratch
	{
		IBuffer* addresses = nullptr;
		IBuffer* counter = nullptr;
		IBuffer* sah_plans = nullptr;
	};

	bool allocateWideScratch(uint32_t max_triangles, WideBuildScratch& scratch);
	bool recordSharedWideBuild(D3D12CommandList& commands, IBuffer& binary_arena, Shared& result,
		const Plan& plan, const WideBuildScratch& scratch);
	void pollWideCounts(Shared& hierarchy);

	D3D12RenderDevice& device_;
	RadeonRaysContext& sdk_;
	RadeonRaysResources& buffers_;
#ifndef BOREAL_DEPLOY
	RadeonRaysStats& counters_;
#endif
	IPipelineState* allocate_pipeline_ = nullptr;
	IPipelineState* emit_pipeline_ = nullptr;
	IPipelineState* treelet_init_pipeline_ = nullptr;
	IPipelineState* treelet_pipeline_ = nullptr;
	IPipelineState* sah_init_pipeline_ = nullptr;
	IPipelineState* sah_plan_pipeline_ = nullptr;
	IPipelineState* depth_first_links_pipeline_ = nullptr;
};

}  // namespace render
