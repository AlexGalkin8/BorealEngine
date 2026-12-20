#include "d3d12radeonrays.hpp"

#include "affinetransform.hpp"
#include "d3d12buffer.hpp"
#include "d3d12commandlist.hpp"
#include "d3d12common.hpp"
#include "d3d12renderdevice.hpp"
#include "d3d12widebvh.hpp"
#include "interface/gpuresourcemanager.h"
#include "pipelinestatemanager.hpp"

#include <radeonrays_dx.h>

#include <engine/core/utility/log.h>
#include <engine/math/aabb.h>
#include <engine/render/debug/gpuprofiler.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <filesystem>
#include <unordered_map>
#include <vector>


namespace render {

namespace {

constexpr uint32_t kDirectionRayBuckets = 64;
constexpr uint32_t kSpatialRayBuckets = 8u * 8u * 8u * 16u;
// Radeon Rays 4.1 DX12 TLAS result layout: BVH2 nodes, followed by aligned inverse/forward transforms.
constexpr size_t kRadeonNodeStride = 64;
constexpr size_t kRadeonTransformStride = 48;
constexpr size_t kRadeonSceneAlignment = 256;
constexpr uint32_t kRadeonSceneTraceGroupSize = 128;
constexpr uint32_t kAlternateRootsPerBlas = 16;
constexpr uint32_t kMaxAlternateEntries = 2048;
constexpr uint32_t kAlternateEntryStride = 32;

struct SharedBlasInstance
{
	uint32_t node_offset;
	uint32_t padding[3];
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
constexpr uint32_t kSharedWideNodeStride = 48;
constexpr uint32_t kSharedWideTriangleStride = 40;
constexpr uint32_t kSharedWideCountBits = 3;
constexpr bool kSharedWideTreeletOptimization = true;
constexpr uint32_t kSharedWideTreeletPasses = 1;
constexpr bool kSharedWideSahBuild = true;
constexpr bool kSharedWideDepthFirstLayout = true;
// SahWidePlan: four costs or layout words, four node counts, splits and arrivals or triangle count.
constexpr uint32_t kSharedWideSahPlanStride = 40;
constexpr uint32_t kSharedWideCounterCount = 7;
constexpr uint32_t kSahPlanReady = 1;
constexpr uint32_t kSahPlanCapacityFallback = 2;
constexpr uint32_t kSahPlanIncomplete = 3;

constexpr uint32_t kSharedAddressBits = 30;

D3D12_GPU_VIRTUAL_ADDRESS getAddress(const IBuffer& buffer)
{
	return static_cast<const D3D12Buffer&>(buffer).getResource()->GetGPUVirtualAddress();
}

uint32_t getWideNodeBits(uint32_t max_triangles)
{
	return std::bit_width(max_triangles - 1) + kSharedWideCountBits;
}

struct SharedScenePlan
{
	std::vector<SharedBlasInstance> roots;
	std::vector<SharedWideGeometry> geometries;
	std::vector<size_t> binary_offsets;
	uint32_t roots_per_blas = 1;
	uint32_t max_entries = 0;
	uint32_t shared_node_bits = 0;
	uint32_t max_triangles = 0;
	uint32_t wide_node_capacity = 0;
	uint32_t triangle_capacity = 0;
};

bool planWideGeometry(const RadeonRaysInstance& input, std::unordered_map<size_t, uint32_t>& geometry_indices,
	SharedScenePlan& plan, SharedBlasInstance& root)
{
	const auto [entry, inserted] = geometry_indices.try_emplace(input.geometry_offset, static_cast<uint32_t>(plan.geometries.size()));
	if (inserted)
	{
		const uint64_t wide_nodes = std::max(uint64_t{ 1 }, (uint64_t{ input.triangle_count } * 2 - 1) / 3);
		if (wide_nodes > UINT32_MAX - plan.wide_node_capacity || input.triangle_count > UINT32_MAX - plan.triangle_capacity)
		{
			return false;
		}
		SharedWideGeometry geometry{};
		geometry.node_offset = plan.wide_node_capacity;
		geometry.triangle_offset = plan.triangle_capacity;
		geometry.triangle_count = input.triangle_count;
		geometry.root_address = UINT32_MAX;
		plan.geometries.push_back(geometry);
		plan.binary_offsets.push_back(input.geometry_offset);
		plan.wide_node_capacity += static_cast<uint32_t>(wide_nodes);
		plan.triangle_capacity += input.triangle_count;
	}
	const SharedWideGeometry& geometry = plan.geometries[entry->second];
	if (geometry.triangle_count != input.triangle_count)
	{
		return false;
	}
	// Wide traversal reads the BLAS-local ranges directly from the instance header.
	root.node_offset = entry->second;
	root.padding[0] = geometry.node_offset;
	root.padding[1] = geometry.triangle_offset;
	root.padding[2] = geometry.triangle_count;
	return true;
}

bool planSharedScene(std::span<const RadeonRaysInstance> instances, uint32_t first_world_instance, bool shared_wide, SharedScenePlan& plan)
{
	const IBuffer* arena = instances.front().geometry;
	if (!arena || first_world_instance > instances.size() || instances.size() > kMaxAlternateEntries)
	{
		return false;
	}
	const uint32_t instance_count = static_cast<uint32_t>(instances.size());
	const uint32_t world_count = instance_count - first_world_instance;
	if (world_count != 0)
	{
		plan.roots_per_blas = std::min(kAlternateRootsPerBlas, (kMaxAlternateEntries - first_world_instance) / world_count);
	}
	plan.max_entries = world_count * plan.roots_per_blas + first_world_instance;
	plan.roots.reserve(instance_count);
	std::unordered_map<size_t, uint32_t> geometry_indices;
	for (const RadeonRaysInstance& input : instances)
	{
		const uint64_t node_count = uint64_t{ input.triangle_count } * 2 - 1;
		if (input.geometry != arena || input.triangle_count == 0 || input.geometry_offset % kRadeonNodeStride != 0 ||
			input.geometry_offset > arena->getDesc().size || node_count * kRadeonNodeStride > arena->getDesc().size - input.geometry_offset ||
			input.geometry_offset / kRadeonNodeStride > UINT32_MAX)
		{
			return false;
		}
		const math::Matrix4x4& m = input.world;
		if (plan.roots.size() >= first_world_instance && m != math::Matrix4x4::identity())
		{
			return false;
		}
		plan.max_triangles = std::max(plan.max_triangles, input.triangle_count);
		SharedBlasInstance root{ static_cast<uint32_t>(input.geometry_offset / kRadeonNodeStride), {},
			{ { m.m00, m.m01, m.m02, m.m03 }, { m.m10, m.m11, m.m12, m.m13 }, { m.m20, m.m21, m.m22, m.m23 } } };
		if (shared_wide && !planWideGeometry(input, geometry_indices, plan, root))
		{
			return false;
		}
		plan.roots.push_back(root);
	}
	if (!D3D12RadeonRays::canBuildSharedScene(instance_count, plan.max_triangles, shared_wide))
	{
		return false;
	}
	if (shared_wide)
	{
		plan.shared_node_bits = getWideNodeBits(plan.max_triangles);
	}
	else if (first_world_instance == 0)
	{
		// A binary BLAS can use instance leaves when direct references do not fit.
		const uint64_t max_index = uint64_t{ plan.max_triangles - 1 } * 2;
		const uint32_t node_bits = std::max(1u, static_cast<uint32_t>(std::bit_width(max_index)));
		if (node_bits + std::bit_width(instance_count - 1) <= kSharedAddressBits)
		{
			plan.shared_node_bits = node_bits;
		}
	}
	return true;
}


size_t getSceneTransformOffset(uint32_t instance_count)
{
	const size_t nodes_size = (size_t{ instance_count } * 2 - 1) * kRadeonNodeStride;
	return (nodes_size + kRadeonSceneAlignment - 1) & ~(kRadeonSceneAlignment - 1);
}

struct RaySortingConstants
{
	uint32_t ray_count;
	uint32_t sorting_mode;
	uint32_t bucket_count;
	uint32_t padding0;
	math::Vector3 bounds_min;
	float padding1;
	math::Vector3 inv_bounds_size;
	float padding2;
};

static_assert(sizeof(RaySortingConstants) == 12 * sizeof(uint32_t));
static_assert(sizeof(RadeonRaysInstanceHitRemap) == 4 * sizeof(uint32_t));

bool isPrimaryRayStage(ERayTraceStage stage)
{
	return stage == ERayTraceStage::kDiffusePrimary || stage == ERayTraceStage::kGiPrimary || stage == ERayTraceStage::kSpecularPrimary;
}

}  // namespace

#ifndef BOREAL_DEPLOY
namespace {

constexpr uint32_t kRayStageCount = static_cast<uint32_t>(ERayTraceStage::kCount);
using TraceGpuCounts = std::array<std::array<uint32_t, 4>, kRayStageCount + 2>;

}  // namespace
#endif

struct D3D12RadeonRays::Impl
{
	struct Stream
	{
		RRCommandStream handle = nullptr;
		uint64_t fence = 0;
	};

	struct RetiredScratch
	{
		IBuffer* buffer;
		FenceValue fence = 0;
	};

	struct SharedHierarchy
	{
		explicit SharedHierarchy(GpuResourceManager& manager) : resources(manager) {}
		SharedHierarchy(const SharedHierarchy&) = delete;
		SharedHierarchy& operator=(const SharedHierarchy&) = delete;

		GpuResourceManager& resources;
		IBuffer* nodes = nullptr;
		IBuffer* roots = nullptr;
		uint32_t top_node_count = 0;
		uint32_t max_entries = 0;
		uint32_t roots_per_blas = 0;
		IBuffer* shared_blas = nullptr;
		uint32_t shared_node_bits = 0;
		IBuffer* wide_arena = nullptr;
		IBuffer* wide_geometries = nullptr;
		size_t wide_triangle_offset = 0;
		IBuffer* wide_counts_readback = nullptr;
		uint64_t wide_counts_fence = 0;
		std::vector<SharedWideGeometry> wide_build_geometries;
		std::vector<SharedBlasInstance> wide_roots;
		std::vector<uint32_t> wide_node_counts;
		uint64_t wide_compaction_attempt_fence = 0;
#ifndef BOREAL_DEPLOY
		BvhMemoryStats wide_memory;
		uint64_t wide_record_capacity = 0;
		std::optional<uint32_t> wide_nodes;
		std::optional<uint32_t> wide_leaves;
#endif
#ifndef BOREAL_DEPLOY
		BvhMemoryStats memory;
		IBuffer* alternate_readback = nullptr;
		uint64_t alternate_fence = 0;
		uint32_t alternate_entry_count = 0;
		uint32_t alternate_node_count = 0;
#endif

		~SharedHierarchy()
		{
			if (nodes)
			{
				resources.releaseBuffer(*nodes);
			}
			if (roots)
			{
				resources.releaseBuffer(*roots);
			}
			for (IBuffer* buffer : { wide_arena, wide_geometries })
			{
				if (buffer)
				{
					resources.releaseBuffer(*buffer);
				}
			}
#ifndef BOREAL_DEPLOY
			if (alternate_readback)
			{
				resources.releaseBuffer(*alternate_readback);
			}
#endif
			if (wide_counts_readback)
			{
				resources.releaseBuffer(*wide_counts_readback);
			}
		}
	};

	struct RegisteredScene
	{
		RegisteredScene(Impl& owner, RRDevicePtr scene, IBuffer& remap, IBuffer* primitives, uint32_t count)
			: sdk(owner)
			, handle(scene)
			, hit_remap(&remap)
			, primitive_remap(primitives)
			, instance_count(count)
		{
		}

		RegisteredScene(const RegisteredScene&) = delete;
		RegisteredScene& operator=(const RegisteredScene&) = delete;

		~RegisteredScene()
		{
			sdk.release_buffer(sdk.context, handle);
		}

		Impl& sdk;
		RRDevicePtr handle;
		IBuffer* hit_remap;
		IBuffer* primitive_remap;
		uint32_t instance_count;
		uint32_t first_world_instance = UINT32_MAX;
		std::unique_ptr<SharedHierarchy> hierarchy;
		bool shared_blas = false;
		bool shared_wide = false;
		bool ready = false;
	};

	struct Buffers
	{
		Impl& sdk;
		std::array<RRDevicePtr, 5> handles{};
		size_t count = 0;

		RRDevicePtr wrap(IBuffer& buffer, size_t offset = 0)
		{
			RRDevicePtr& handle = handles[count++];
			const auto& native = static_cast<D3D12Buffer&>(buffer);
			return sdk.wrap_buffer(sdk.context, native.getResource(), offset, &handle) == RR_SUCCESS ? handle : nullptr;
		}

		~Buffers()
		{
			for (size_t i = 0; i < count; ++i)
			{
				if (handles[i])
				{
					sdk.release_buffer(sdk.context, handles[i]);
				}
			}
		}
	};

	struct CompactionBuffers
	{
		IBuffer* rays = nullptr;
		IBuffer* hits = nullptr;
		IBuffer* indices = nullptr;
		IBuffer* count = nullptr;
		uint32_t capacity = 0;

		std::array<IBuffer*, 4> all() const { return { rays, hits, indices, count }; }
	};

	struct ShadowCache
	{
		static constexpr uint32_t kCapacity = 1u << 20;
		IBuffer* owners = nullptr;
		IBuffer* keys = nullptr;
		IBuffer* visibility = nullptr;
		IBuffer* geometry = nullptr;
		uint32_t batch = 0;

		std::array<IBuffer*, 3> all() const { return { owners, keys, visibility }; }
	};

	RRCommandStream wrap(ICommandList& commands)
	{
		auto& native = static_cast<D3D12CommandList&>(commands);
		RRCommandStream stream = nullptr;
		if (wrap_list(context, native.getD3D12CommandList(), &stream) != RR_SUCCESS)
		{
			return nullptr;
		}
		streams.push_back({ stream });
		return stream;
	}

	bool reserveTraceScratch(uint32_t ray_count)
	{
		if (ray_count <= trace_scratch_capacity)
		{
			return true;
		}
		size_t size = 0;
		if (trace_sizes(context, ray_count, &size) != RR_SUCCESS || size == 0)
		{
			return false;
		}
		IBuffer* buffer = device.getResourceManager().createBuffer({ size, 0, sizeof(uint32_t), EBufferUsage::kUnorderedAccess });
		if (!buffer)
		{
			return false;
		}
		SET_RENDER_OBJECT_DEBUG_NAME(*buffer, "RadeonRaysTraceScratch");
		if (trace_scratch)
		{
			// Earlier command lists in the current frame may still reference the old allocation.
			retired_scratch.push_back({ trace_scratch });
		}
		trace_scratch = buffer;
		trace_scratch_capacity = ray_count;
		return true;
	}

	bool reserveCompaction(uint32_t ray_count)
	{
		if (!compaction_pipeline_attempted)
		{
			compaction_pipeline_attempted = true;
			ComputePipelineDesc desc{};
			desc.shader_state.shader_name = "gi/ray_compaction";
			desc.resource_layout_state[0] = RootParameter::makeSRVDescriptor(0);
			desc.resource_layout_state[1] = RootParameter::makeUAVDescriptor(0);
			desc.resource_layout_state[2] = RootParameter::makeUAVDescriptor(1);
			desc.resource_layout_state[3] = RootParameter::makeUAVDescriptor(2);
			desc.resource_layout_state[4] = RootParameter::makeConstants32Bits(0, 4);
			compaction_pipeline = device.getPipelineStateManager().createPipelineState(desc);
			desc.shader_state.addDefine(L"RAY_COMPACT_SCATTER", L"1");
			desc.resource_layout_state = {};
			desc.resource_layout_state[0] = RootParameter::makeSRVDescriptor(0);
			desc.resource_layout_state[1] = RootParameter::makeSRVDescriptor(1);
			desc.resource_layout_state[2] = RootParameter::makeUAVDescriptor(0);
			desc.resource_layout_state[3] = RootParameter::makeConstants32Bits(0, 4);
			scatter_pipeline = device.getPipelineStateManager().createPipelineState(desc);
		}
		if (!compaction_pipeline || !scatter_pipeline)
		{
			return false;
		}
		if (ray_count <= compaction.capacity)
		{
			return true;
		}
		auto& resources = device.getResourceManager();
		constexpr auto usage = EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess;
		const auto allocate = [&](uint32_t count, uint32_t stride, EBufferUsage flags, const char* name)
		{
			IBuffer* buffer = resources.createBuffer({ size_t{count} * stride, 0, stride, flags });
			if (buffer)
			{
				SET_RENDER_OBJECT_DEBUG_NAME(*buffer, name);
			}
			return buffer;
		};
		CompactionBuffers next{
			allocate(ray_count, 32, usage, "RadeonRaysCompactedRays"),
			allocate(ray_count, 16, usage, "RadeonRaysCompactedHits"),
			allocate(ray_count, 4, usage, "RadeonRaysCompactIndices"),
			allocate(1, 4, usage, "RadeonRaysActiveCount"), ray_count
		};
		if (!next.rays || !next.hits || !next.indices || !next.count)
		{
			for (IBuffer* buffer : next.all())
			{
				if (buffer)
				{
					resources.releaseBuffer(*buffer);
				}
			}
			return false;
		}
		for (IBuffer* buffer : compaction.all())
		{
			if (buffer)
			{
				retired_scratch.push_back({ buffer });
			}
		}
		compaction = next;
		return true;
	}

	bool reserveSorting()
	{
		if (!sorting_pipeline_attempted)
		{
			sorting_pipeline_attempted = true;
			ComputePipelineDesc histogram{};
			histogram.shader_state.shader_name = "gi/ray_sorting";
			histogram.shader_state.addDefine(L"RAY_SORT_HISTOGRAM", L"1");
			histogram.resource_layout_state[0] = RootParameter::makeSRVDescriptor(0);
			histogram.resource_layout_state[1] = RootParameter::makeUAVDescriptor(0);
			histogram.resource_layout_state[2] = RootParameter::makeConstants32Bits(0, sizeof(RaySortingConstants) / sizeof(uint32_t));
			sort_histogram_pipeline = device.getPipelineStateManager().createPipelineState(histogram);
			ComputePipelineDesc prefix{};
			prefix.shader_state.shader_name = "gi/ray_sorting";
			prefix.shader_state.addDefine(L"RAY_SORT_PREFIX", L"1");
			prefix.resource_layout_state[0] = RootParameter::makeUAVDescriptor(0);
			prefix.resource_layout_state[1] = RootParameter::makeUAVDescriptor(1);
			prefix.resource_layout_state[2] = RootParameter::makeConstants32Bits(0, sizeof(RaySortingConstants) / sizeof(uint32_t));
			sort_prefix_pipeline = device.getPipelineStateManager().createPipelineState(prefix);
			ComputePipelineDesc pack{};
			pack.shader_state.shader_name = "gi/ray_sorting";
			pack.resource_layout_state[0] = RootParameter::makeSRVDescriptor(0);
			pack.resource_layout_state[1] = RootParameter::makeUAVDescriptor(0);
			pack.resource_layout_state[2] = RootParameter::makeUAVDescriptor(1);
			pack.resource_layout_state[3] = RootParameter::makeUAVDescriptor(2);
			pack.resource_layout_state[4] = RootParameter::makeConstants32Bits(0, sizeof(RaySortingConstants) / sizeof(uint32_t));
			sort_pack_pipeline = device.getPipelineStateManager().createPipelineState(pack);
		}
		if (!sort_histogram_pipeline || !sort_prefix_pipeline || !sort_pack_pipeline)
		{
			return false;
		}
		if (!sort_buckets)
		{
			sort_buckets = device.getResourceManager().createBuffer({ size_t{kSpatialRayBuckets} * sizeof(uint32_t), 0, sizeof(uint32_t),
				EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess });
			if (sort_buckets)
			{
				SET_RENDER_OBJECT_DEBUG_NAME(*sort_buckets, "RadeonRaysSortBuckets");
			}
		}
		return sort_buckets != nullptr;
	}

	void sortRays(D3D12CommandList& commands, IBuffer& rays, uint32_t count, size_t ray_offset)
	{
		PROFILE_GPU(commands, "Sort active primary rays");
		using State = EResourceState;
		const ERaySortingMode mode = sorting_bounds.isValid() ? sorting_mode : ERaySortingMode::kDirection;
		const bool spatial = mode == ERaySortingMode::kOriginDirection;
		const uint32_t bucket_count = spatial ? kSpatialRayBuckets : kDirectionRayBuckets;
		const math::Vector3 bounds_min = spatial ? sorting_bounds.min : math::Vector3{};
		const math::Vector3 extent = spatial ? sorting_bounds.size() : math::Vector3{ 1.0f, 1.0f, 1.0f };
		const math::Vector3 inv_extent{ 1.0f / std::max(extent.x, 1e-4f), 1.0f / std::max(extent.y, 1e-4f), 1.0f / std::max(extent.z, 1e-4f) };
		RaySortingConstants constants{ count, static_cast<uint32_t>(mode), bucket_count, 0, bounds_min, 0.0f, inv_extent, 0.0f };
		constexpr uint32_t kConstants = sizeof(RaySortingConstants) / sizeof(uint32_t);
		for (IBuffer* buffer : compaction.all())
		{
			commands.transitionBuffer(*buffer, State::kCommon, State::kUnorderedAccess);
		}
		commands.transitionBuffer(*sort_buckets, State::kCommon, State::kUnorderedAccess);
		commands.transitionBuffer(rays, State::kUnorderedAccess, State::kShaderResource);
		auto* native = commands.getD3D12CommandList();
		{
			PROFILE_GPU(commands, "Ray bucket histogram");
			commands.setPipelineState(*sort_histogram_pipeline);
			native->SetComputeRootShaderResourceView(0, getAddress(rays) + ray_offset);
			native->SetComputeRootUnorderedAccessView(1, getAddress(*sort_buckets));
			constants.ray_count = 0;
			commands.setComputeRoot32BitConstants(2, kConstants, &constants);
			commands.dispatch((bucket_count + 127) / 128, 1, 1);
			commands.bufferUavBarrier(*sort_buckets);
			constants.ray_count = count;
			commands.setComputeRoot32BitConstants(2, kConstants, &constants);
			commands.dispatch((count + 127) / 128, 1, 1);
			commands.bufferUavBarrier(*sort_buckets);
		}
		{
			PROFILE_GPU(commands, "Ray bucket prefix sum");
			commands.setPipelineState(*sort_prefix_pipeline);
			native->SetComputeRootUnorderedAccessView(0, getAddress(*sort_buckets));
			native->SetComputeRootUnorderedAccessView(1, getAddress(*compaction.count));
			commands.setComputeRoot32BitConstants(2, kConstants, &constants);
			commands.dispatch(1, 1, 1);
			commands.bufferUavBarrier(*sort_buckets);
			commands.bufferUavBarrier(*compaction.count);
		}
		{
			PROFILE_GPU(commands, "Pack sorted primary rays");
			commands.setPipelineState(*sort_pack_pipeline);
			native->SetComputeRootShaderResourceView(0, getAddress(rays) + ray_offset);
			native->SetComputeRootUnorderedAccessView(1, getAddress(*sort_buckets));
			native->SetComputeRootUnorderedAccessView(2, getAddress(*compaction.rays));
			native->SetComputeRootUnorderedAccessView(3, getAddress(*compaction.indices));
			commands.setComputeRoot32BitConstants(4, kConstants, &constants);
			commands.dispatch((count + 127) / 128, 1, 1);
			commands.bufferUavBarrier(*compaction.rays);
		}
		commands.transitionBuffer(*sort_buckets, State::kUnorderedAccess, State::kCommon);
		commands.transitionBuffer(rays, State::kShaderResource, State::kUnorderedAccess);
	}

	bool reserveShadowCache()
	{
		if (!cache_pipeline_attempted)
		{
			cache_pipeline_attempted = true;
			ComputePipelineDesc claim{};
			claim.shader_state.shader_name = "gi/ray_compaction";
			claim.shader_state.addDefine(L"RAY_CACHE_CLAIM", L"1");
			claim.resource_layout_state[0] = RootParameter::makeSRVDescriptor(0);
			claim.resource_layout_state[1] = RootParameter::makeUAVDescriptor(0);
			claim.resource_layout_state[2] = RootParameter::makeUAVDescriptor(1);
			claim.resource_layout_state[3] = RootParameter::makeConstants32Bits(0, 4);
			cache_claim_pipeline = device.getPipelineStateManager().createPipelineState(claim);
			ComputePipelineDesc pack{};
			pack.shader_state.shader_name = "gi/ray_compaction";
			pack.shader_state.addDefine(L"RAY_REUSE_VISIBILITY", L"1");
			pack.resource_layout_state[0] = RootParameter::makeSRVDescriptor(0);
			pack.resource_layout_state[1] = RootParameter::makeUAVDescriptor(0);
			pack.resource_layout_state[2] = RootParameter::makeUAVDescriptor(1);
			pack.resource_layout_state[3] = RootParameter::makeUAVDescriptor(2);
			pack.resource_layout_state[4] = RootParameter::makeConstants32Bits(0, 4);
			pack.resource_layout_state[5] = RootParameter::makeSRVDescriptor(1);
			pack.resource_layout_state[6] = RootParameter::makeSRVDescriptor(2);
			cache_pack_pipeline = device.getPipelineStateManager().createPipelineState(pack);
			ComputePipelineDesc scatter{};
			scatter.shader_state.shader_name = "gi/ray_compaction";
			scatter.shader_state.addDefine(L"RAY_REUSE_VISIBILITY", L"1");
			scatter.shader_state.addDefine(L"RAY_COMPACT_SCATTER", L"1");
			scatter.resource_layout_state[0] = RootParameter::makeSRVDescriptor(0);
			scatter.resource_layout_state[1] = RootParameter::makeSRVDescriptor(1);
			scatter.resource_layout_state[2] = RootParameter::makeUAVDescriptor(0);
			scatter.resource_layout_state[3] = RootParameter::makeConstants32Bits(0, 4);
			scatter.resource_layout_state[4] = RootParameter::makeSRVDescriptor(2);
			scatter.resource_layout_state[5] = RootParameter::makeSRVDescriptor(3);
			scatter.resource_layout_state[6] = RootParameter::makeSRVDescriptor(4);
			scatter.resource_layout_state[7] = RootParameter::makeUAVDescriptor(1);
			cache_scatter_pipeline = device.getPipelineStateManager().createPipelineState(scatter);
		}
		if (!cache_claim_pipeline || !cache_pack_pipeline || !cache_scatter_pipeline)
		{
			return false;
		}
		if (shadow_cache.owners)
		{
			return true;
		}
		auto& resources = device.getResourceManager();
		constexpr auto usage = EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess;
		const auto allocate = [&](uint32_t stride, const char* name)
		{
			IBuffer* buffer = resources.createBuffer({ size_t{ShadowCache::kCapacity} * stride, 0, stride, usage });
			if (buffer)
			{
				SET_RENDER_OBJECT_DEBUG_NAME(*buffer, name);
			}
			return buffer;
		};
		ShadowCache next{ allocate(4, "RadeonRaysShadowOwners"), allocate(36, "RadeonRaysShadowKeys"), allocate(4, "RadeonRaysShadowVisibility") };
		if (!next.owners || !next.keys || !next.visibility)
		{
			for (IBuffer* buffer : next.all())
			{
				if (buffer)
				{
					resources.releaseBuffer(*buffer);
				}
			}
			return false;
		}
		shadow_cache = next;
		return true;
	}

	void claimShadowRays(D3D12CommandList& commands, IBuffer& rays, uint32_t count, size_t ray_offset, IBuffer& geometry)
	{
		PROFILE_GPU(commands, "Claim shadow visibility cache");
		using State = EResourceState;
		if (shadow_cache.geometry != &geometry)
		{
			shadow_cache.geometry = &geometry;
			shadow_cache.batch = 0;
		}
		++shadow_cache.batch;
		for (IBuffer* buffer : shadow_cache.all())
		{
			commands.transitionBuffer(*buffer, State::kCommon, State::kUnorderedAccess);
		}
		commands.setPipelineState(*cache_claim_pipeline);
		auto* native = commands.getD3D12CommandList();
		native->SetComputeRootShaderResourceView(0, getAddress(rays) + ray_offset);
		native->SetComputeRootUnorderedAccessView(1, getAddress(*shadow_cache.owners));
		native->SetComputeRootUnorderedAccessView(2, getAddress(*shadow_cache.keys));
		if (shadow_cache.batch == 1)
		{
			const uint32_t reset[] = { 0, 0, 0, ShadowCache::kCapacity - 1 };
			commands.setComputeRoot32BitConstants(3, 4, reset);
			commands.dispatch(ShadowCache::kCapacity / 128, 1, 1);
			commands.bufferUavBarrier(*shadow_cache.owners);
		}
		const uint32_t constants[] = { count, 0, shadow_cache.batch, ShadowCache::kCapacity - 1 };
		commands.setComputeRoot32BitConstants(3, 4, constants);
		commands.dispatch((count + 127) / 128, 1, 1);
		commands.transitionBuffer(*shadow_cache.owners, State::kUnorderedAccess, State::kShaderResource);
		commands.transitionBuffer(*shadow_cache.keys, State::kUnorderedAccess, State::kShaderResource);
	}

	void compactRays(D3D12CommandList& commands, IBuffer& geometry, IBuffer& rays, uint32_t count, size_t ray_offset, bool cached)
	{
		PROFILE_GPU(commands, "Compact active rays");
		using State = EResourceState;
		for (IBuffer* buffer : compaction.all())
		{
			commands.transitionBuffer(*buffer, State::kCommon, State::kUnorderedAccess);
		}
		commands.transitionBuffer(rays, State::kUnorderedAccess, State::kShaderResource);
		if (cached)
		{
			claimShadowRays(commands, rays, count, ray_offset, geometry);
		}
		commands.setPipelineState(cached ? *cache_pack_pipeline : *compaction_pipeline);
		auto* native = commands.getD3D12CommandList();
		native->SetComputeRootShaderResourceView(0, getAddress(rays) + ray_offset);
		native->SetComputeRootUnorderedAccessView(1, getAddress(*compaction.rays));
		native->SetComputeRootUnorderedAccessView(2, getAddress(*compaction.indices));
		native->SetComputeRootUnorderedAccessView(3, getAddress(*compaction.count));
		if (cached)
		{
			native->SetComputeRootShaderResourceView(5, getAddress(*shadow_cache.owners));
			native->SetComputeRootShaderResourceView(6, getAddress(*shadow_cache.keys));
		}
		const uint32_t reset[] = { 0, 0, 0, 0 };
		commands.setComputeRoot32BitConstants(4, 4, reset);
		commands.dispatch(1, 1, 1);
		commands.bufferUavBarrier(*compaction.count);
		const uint32_t constants[] = { count, 0, shadow_cache.batch, ShadowCache::kCapacity - 1 };
		commands.setComputeRoot32BitConstants(4, 4, constants);
		commands.dispatch((count + 127) / 128, 1, 1);
		commands.bufferUavBarrier(*compaction.count);
		commands.bufferUavBarrier(*compaction.rays);
		commands.transitionBuffer(rays, State::kShaderResource, State::kUnorderedAccess);
	}

	void scatterHits(D3D12CommandList& commands, IBuffer& rays, IBuffer& hits, uint32_t count, size_t ray_offset, size_t hit_offset,
		bool closest_hit, bool traced, bool cached)
	{
		PROFILE_GPU(commands, "Scatter compacted hits");
		using State = EResourceState;
		commands.transitionBuffer(*compaction.indices, State::kUnorderedAccess, State::kShaderResource);
		commands.transitionBuffer(*compaction.hits, State::kUnorderedAccess, State::kShaderResource);
		if (traced)
		{
			commands.setPipelineState(cached ? *cache_scatter_pipeline : *scatter_pipeline);
			auto* native = commands.getD3D12CommandList();
			native->SetComputeRootShaderResourceView(0, getAddress(*compaction.indices));
			native->SetComputeRootShaderResourceView(1, getAddress(*compaction.hits));
			native->SetComputeRootUnorderedAccessView(2, getAddress(hits) + hit_offset);
			if (cached)
			{
				commands.transitionBuffer(rays, State::kUnorderedAccess, State::kShaderResource);
				native->SetComputeRootShaderResourceView(4, getAddress(rays) + ray_offset);
				native->SetComputeRootShaderResourceView(5, getAddress(*shadow_cache.owners));
				native->SetComputeRootShaderResourceView(6, getAddress(*shadow_cache.keys));
				native->SetComputeRootUnorderedAccessView(7, getAddress(*shadow_cache.visibility));
			}
			const uint32_t constants[] = { count, closest_hit ? 1u : 0u, shadow_cache.batch, ShadowCache::kCapacity - 1 };
			commands.setComputeRoot32BitConstants(3, 4, constants);
			commands.dispatch((count + 127) / 128, 1, 1);
			if (cached)
			{
				commands.transitionBuffer(rays, State::kShaderResource, State::kUnorderedAccess);
			}
		}
		if (cached)
		{
			commands.transitionBuffer(*shadow_cache.owners, State::kShaderResource, State::kCommon);
			commands.transitionBuffer(*shadow_cache.keys, State::kShaderResource, State::kCommon);
			commands.transitionBuffer(*shadow_cache.visibility, State::kUnorderedAccess, State::kCommon);
			if (!traced)
			{
				shadow_cache.batch = 0;
			}
		}
		commands.transitionBuffer(*compaction.indices, State::kShaderResource, State::kCommon);
		commands.transitionBuffer(*compaction.hits, State::kShaderResource, State::kCommon);
		commands.transitionBuffer(*compaction.rays, State::kUnorderedAccess, State::kCommon);
		commands.transitionBuffer(*compaction.count, State::kUnorderedAccess, State::kCommon);
	}

	static constexpr uint32_t kSurfaceTransformWords = kRadeonTransformStride / sizeof(uint32_t);
	static constexpr uint32_t kSurfaceRangeWords = 5;

	bool prepareSurfaceUpdates(const RadeonRaysSurfaceUpdates& surfaces, std::span<const RadeonRaysInstanceHitRemap> remap)
	{
		for (const RadeonRaysSurfaceUpdate& draw : surfaces.draws)
		{
			if (draw.instance >= remap.size() || !draw.vertex_buffer || draw.vertex_stride < 3 * sizeof(float) ||
				draw.vertex_stride % sizeof(float) != 0 || draw.vertex_buffer->getDesc().size > UINT32_MAX)
			{
				return false;
			}
			const auto& range = remap[draw.instance];
			const size_t end = size_t{ range.first_triangle } + range.triangle_count;
			if (!range.triangle_count || end > surfaces.triangles.getDesc().size / (4 * sizeof(uint32_t)) ||
				end > surfaces.vertices.getDesc().size / (9 * sizeof(float)))
			{
				return false;
			}
		}
		if (!surface_update_pipeline)
		{
			ComputePipelineDesc desc{};
			desc.shader_state.shader_name = "gi/radeon_surface_update";
			desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, kSurfaceTransformWords + kSurfaceRangeWords);
			desc.resource_layout_state[1] = RootParameter::makeSRVDescriptor(0);
			desc.resource_layout_state[2] = RootParameter::makeSRVDescriptor(1);
			desc.resource_layout_state[3] = RootParameter::makeUAVDescriptor(0);
			desc.resource_layout_state[4] = RootParameter::makeUAVDescriptor(1);
			surface_update_pipeline = device.getPipelineStateManager().createPipelineState(desc);
		}
		return surface_update_pipeline != nullptr;
	}

	void updateSurfaces(D3D12CommandList& commands, const RadeonRaysSurfaceUpdates& surfaces, std::span<const SharedBlasInstance> roots,
		std::span<const RadeonRaysInstanceHitRemap> remap)
	{
		PROFILE_GPU(commands, "Update moved ray tracing surfaces");
		using State = EResourceState;
		commands.transitionBuffer(surfaces.triangles, State::kCommon, State::kShaderResource);
		commands.transitionBuffer(surfaces.vertices, State::kCommon, State::kUnorderedAccess);
		commands.transitionBuffer(surfaces.materials, State::kCommon, State::kUnorderedAccess);
		commands.setPipelineState(*surface_update_pipeline);
		auto* native = commands.getD3D12CommandList();
		native->SetComputeRootShaderResourceView(2, getAddress(surfaces.triangles));
		native->SetComputeRootUnorderedAccessView(3, getAddress(surfaces.vertices));
		native->SetComputeRootUnorderedAccessView(4, getAddress(surfaces.materials));

		// Draws write disjoint triangle and material ranges. Mesh vertex buffers promote to read-only use.
		constexpr uint32_t kGroupSize = 64;
		constexpr uint32_t kMaxTriangles = kGroupSize * D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION;
		for (const RadeonRaysSurfaceUpdate& draw : surfaces.draws)
		{
			const auto& range = remap[draw.instance];
			native->SetComputeRootShaderResourceView(1, getAddress(*draw.vertex_buffer));
			commands.setComputeRoot32BitConstants(0, kSurfaceTransformWords, roots[draw.instance].world);
			for (uint32_t offset = 0; offset < range.triangle_count;)
			{
				const uint32_t count = std::min(kMaxTriangles, range.triangle_count - offset);
				const uint32_t constants[] = { range.first_triangle, range.triangle_count, draw.vertex_stride, draw.surface_offset, offset };
				commands.setComputeRoot32BitConstants(0, kSurfaceRangeWords, constants, kSurfaceTransformWords);
				commands.dispatch((count + kGroupSize - 1) / kGroupSize, 1, 1);
				offset += count;
			}
		}
		commands.transitionBuffer(surfaces.triangles, State::kShaderResource, State::kCommon);
		commands.transitionBuffer(surfaces.vertices, State::kUnorderedAccess, State::kCommon);
		commands.transitionBuffer(surfaces.materials, State::kUnorderedAccess, State::kCommon);
	}

	bool buildAlternateRoots(D3D12CommandList& commands, SharedHierarchy& hierarchy, uint32_t first_world_instance,
		D3D12_GPU_VIRTUAL_ADDRESS roots_address)
	{
		const bool wide = hierarchy.wide_arena != nullptr;
		const bool direct = hierarchy.shared_node_bits != 0;
		auto*& pipeline = wide ? shared_wide_root_pipeline :
			direct ? shared_direct_root_pipeline : shared_root_pipeline;
		if (!pipeline)
		{
			ComputePipelineDesc desc{};
			desc.shader_state.shader_name = "gi/radeon_alternate_roots";
			desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, direct ? 5 : 4);
			desc.resource_layout_state[1] = RootParameter::makeSRVDescriptor(0);
			for (uint32_t slot = 0; slot < 3; ++slot)
			{
				desc.resource_layout_state[slot + 2] = RootParameter::makeUAVDescriptor(slot);
			}
			if (direct)
			{
				desc.shader_state.addDefine(L"SHARED_DIRECT_ROOTS", L"1");
			}
			desc.resource_layout_state[5] = RootParameter::makeSRVDescriptor(2);
			if (wide)
			{
				desc.shader_state.addDefine(L"SHARED_WIDE_ROOTS", L"1");
				desc.resource_layout_state[6] = RootParameter::makeSRVDescriptor(3);
			}
			pipeline = device.getPipelineStateManager().createPipelineState(desc);
		}
		if (!pipeline)
		{
			LOG_WARNING("Radeon Rays", "Alternate root builder unavailable.");
			return false;
		}
		auto& resources = device.getResourceManager();
		constexpr auto usage = EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess;
		IBuffer* entries = resources.createBuffer({ size_t{ hierarchy.max_entries } * kAlternateEntryStride, 0, kAlternateEntryStride, usage });
		IBuffer* counts = resources.createBuffer({ 2 * sizeof(uint32_t), 0, sizeof(uint32_t), usage });
		if (entries)
		{
			retired_scratch.push_back({ entries });
		}
		if (counts)
		{
			retired_scratch.push_back({ counts });
		}
		if (!entries || !counts)
		{
			LOG_WARNING("Radeon Rays", "Alternate root build allocation failed.");
			return false;
		}
		SET_RENDER_OBJECT_DEBUG_NAME(*entries, "RadeonAlternateRootEntries");
		SET_RENDER_OBJECT_DEBUG_NAME(*counts, "RadeonAlternateRootCounts");
		using State = EResourceState;
		PROFILE_GPU(commands, "Build alternate-root TLAS");
		commands.transitionBuffer(*entries, State::kCommon, State::kUnorderedAccess);
		commands.transitionBuffer(*counts, State::kCommon, State::kUnorderedAccess);
		commands.setPipelineState(*pipeline);
		const uint32_t constants[] = { hierarchy.top_node_count, first_world_instance, hierarchy.roots_per_blas,
			hierarchy.max_entries, hierarchy.shared_node_bits };
		commands.setComputeRoot32BitConstants(0, direct ? 5 : 4, constants);
		auto* native = commands.getD3D12CommandList();
		native->SetComputeRootShaderResourceView(1, roots_address);
		native->SetComputeRootUnorderedAccessView(2, getAddress(*hierarchy.nodes));
		native->SetComputeRootUnorderedAccessView(3, getAddress(*entries));
		native->SetComputeRootUnorderedAccessView(4, getAddress(*counts));
		if (wide)
		{
			native->SetComputeRootShaderResourceView(5, getAddress(*hierarchy.wide_arena));
			native->SetComputeRootShaderResourceView(6, getAddress(*hierarchy.wide_geometries));
		}
		else
		{
			native->SetComputeRootShaderResourceView(5, getAddress(*hierarchy.shared_blas));
		}
		commands.dispatch(1, 1, 1);
#ifndef BOREAL_DEPLOY
		// Only static clusters expand into multiple roots. Moving local instances preserves both counts.
		if (hierarchy.alternate_readback || hierarchy.alternate_entry_count != 0)
		{
			return true;
		}
		hierarchy.alternate_readback = resources.createBuffer({ 2 * sizeof(uint32_t), 0, 0, EBufferUsage::kCpuRead });
		if (hierarchy.alternate_readback)
		{
			commands.transitionBuffer(*counts, State::kUnorderedAccess, State::kCopySrc);
			commands.copyBufferToReadback(*counts, *hierarchy.alternate_readback, 2 * sizeof(uint32_t));
			commands.transitionBuffer(*counts, State::kCopySrc, State::kCommon);
		}
#endif
		return true;
	}

	bool refitWideRoots(D3D12CommandList& commands, SharedHierarchy& hierarchy, uint32_t first_world_instance,
		D3D12_GPU_VIRTUAL_ADDRESS roots_address)
	{
		if (!shared_wide_refit_pipeline)
		{
			ComputePipelineDesc desc{};
			desc.shader_state.shader_name = "gi/radeon_alternate_roots";
			desc.shader_state.addDefine(L"SHARED_DIRECT_ROOTS", L"1");
			desc.shader_state.addDefine(L"SHARED_WIDE_ROOTS", L"1");
			desc.shader_state.addDefine(L"SHARED_WIDE_REFIT", L"1");
			desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, 5);
			desc.resource_layout_state[1] = RootParameter::makeSRVDescriptor(0);
			desc.resource_layout_state[2] = RootParameter::makeUAVDescriptor(0);
			desc.resource_layout_state[3] = RootParameter::makeSRVDescriptor(3);
			shared_wide_refit_pipeline = device.getPipelineStateManager().createPipelineState(desc);
			if (!shared_wide_refit_pipeline)
			{
				return false;
			}
		}

		PROFILE_GPU(commands, "Refit alternate-root TLAS");
		commands.setPipelineState(*shared_wide_refit_pipeline);
		const uint32_t constants[] = { hierarchy.top_node_count, first_world_instance, hierarchy.roots_per_blas,
			hierarchy.max_entries, hierarchy.shared_node_bits };
		commands.setComputeRoot32BitConstants(0, 5, constants);
		auto* native = commands.getD3D12CommandList();
		native->SetComputeRootShaderResourceView(1, roots_address);
		native->SetComputeRootUnorderedAccessView(2, getAddress(*hierarchy.nodes));
		native->SetComputeRootShaderResourceView(3, getAddress(*hierarchy.wide_geometries));
		commands.dispatch(1, 1, 1);
		return true;
	}

	bool allocateSharedHierarchy(SharedHierarchy& hierarchy, const SharedScenePlan& plan)
	{
		GpuResourceManager& resources = hierarchy.resources;
		constexpr EBufferUsage kUsage = EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess;
		hierarchy.shared_node_bits = plan.shared_node_bits;
		hierarchy.max_entries = plan.max_entries;
		hierarchy.roots_per_blas = plan.roots_per_blas;
		hierarchy.top_node_count = static_cast<uint32_t>(plan.roots.size()) * 2 - 1;
		const uint32_t top_capacity = plan.shared_node_bits ? std::max(1u, plan.max_entries - 1) : plan.max_entries * 2 - 1;
		hierarchy.nodes = resources.createBuffer({ size_t{ top_capacity } * kRadeonNodeStride, 0,
			static_cast<uint32_t>(kRadeonNodeStride), kUsage });
		hierarchy.roots = resources.createBuffer({ plan.roots.size() * sizeof(SharedBlasInstance), 0, sizeof(SharedBlasInstance),
			EBufferUsage::kStructured });
		if (!hierarchy.nodes || !hierarchy.roots)
		{
			return false;
		}
		SET_RENDER_OBJECT_DEBUG_NAME(*hierarchy.nodes, "RadeonSharedAlternateTLAS");
		SET_RENDER_OBJECT_DEBUG_NAME(*hierarchy.roots, "RadeonSharedBLASOffsets");
#ifndef BOREAL_DEPLOY
		const auto add_memory = [&](BvhMemoryStats& memory, const IBuffer& buffer)
		{
			const auto desc = static_cast<const D3D12Buffer&>(buffer).getResource()->GetDesc();
			memory.buffer_bytes += buffer.getDesc().size;
			memory.allocated_bytes += device.getD3D12Device()->GetResourceAllocationInfo(0, 1, &desc).SizeInBytes;
		};
		add_memory(hierarchy.memory, *hierarchy.nodes);
		add_memory(hierarchy.memory, *hierarchy.roots);
#endif
		if (plan.geometries.empty())
		{
			return true;
		}
		hierarchy.wide_triangle_offset = size_t{ plan.wide_node_capacity } * kSharedWideNodeStride;
		const size_t arena_bytes = hierarchy.wide_triangle_offset + size_t{ plan.triangle_capacity } * kSharedWideTriangleStride;
		const size_t geometry_bytes = plan.geometries.size() * sizeof(SharedWideGeometry);
		hierarchy.wide_arena = resources.createBuffer({ arena_bytes, 0, sizeof(uint32_t), kUsage });
		hierarchy.wide_geometries = resources.createBuffer({ geometry_bytes, 0, sizeof(SharedWideGeometry), kUsage });
		if (!hierarchy.wide_arena || !hierarchy.wide_geometries)
		{
			return false;
		}
		SET_RENDER_OBJECT_DEBUG_NAME(*hierarchy.wide_arena, "RadeonSharedWideBLAS");
		SET_RENDER_OBJECT_DEBUG_NAME(*hierarchy.wide_geometries, "RadeonSharedWideGeometry");
#ifndef BOREAL_DEPLOY
		add_memory(hierarchy.wide_memory, *hierarchy.wide_arena);
		add_memory(hierarchy.wide_memory, *hierarchy.wide_geometries);
		hierarchy.wide_record_capacity = plan.wide_node_capacity;
#endif
		const size_t count_bytes = plan.geometries.size() * kSharedWideCounterCount * sizeof(uint32_t);
		hierarchy.wide_counts_readback = resources.createBuffer({ count_bytes, 0, 0, EBufferUsage::kCpuRead });
		if (hierarchy.wide_counts_readback)
		{
			SET_RENDER_OBJECT_DEBUG_NAME(*hierarchy.wide_counts_readback, "RadeonSharedWideBuildCounts");
		}
		return true;
	}

	struct WideBuildScratch
	{
		IBuffer* addresses = nullptr;
		IBuffer* counter = nullptr;
		IBuffer* sah_plans = nullptr;
	};

	bool allocateWideScratch(uint32_t max_triangles, WideBuildScratch& scratch)
	{
		GpuResourceManager& resources = device.getResourceManager();
		constexpr EBufferUsage kUsage = EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess;
		// Build-time address maps and counters are reused across BLASes and fence-retired.
		scratch.addresses = resources.createBuffer({ (size_t{ max_triangles } * 2 - 1) * sizeof(uint32_t),
			0, sizeof(uint32_t), kUsage });
		scratch.counter = resources.createBuffer({ kSharedWideCounterCount * sizeof(uint32_t), 0, sizeof(uint32_t), kUsage });
		scratch.sah_plans = kSharedWideSahBuild ? resources.createBuffer({
			size_t{ std::max(1u, max_triangles - 1) } * kSharedWideSahPlanStride, 0, kSharedWideSahPlanStride, kUsage }) : nullptr;
		const auto& [addresses, counter, sah_plans] = scratch;
		for (IBuffer* buffer : { addresses, counter, sah_plans })
		{
			if (buffer)
			{
				retired_scratch.push_back({ buffer });
			}
		}
		if (!addresses || !counter || (kSharedWideSahBuild && !sah_plans))
		{
			return false;
		}
		SET_RENDER_OBJECT_DEBUG_NAME(*addresses, "RadeonSharedWideBuildAddresses");
		SET_RENDER_OBJECT_DEBUG_NAME(*counter, "RadeonSharedWideBuildCounter");
		if (sah_plans)
		{
			SET_RENDER_OBJECT_DEBUG_NAME(*sah_plans, "RadeonSharedWideSahPlans");
		}
		return true;
	}

	bool prepareWideBuildPipelines()
	{
		if (kSharedWideTreeletOptimization && (!shared_wide_treelet_init_pipeline || !shared_wide_treelet_pipeline))
		{
			ComputePipelineDesc desc{};
			desc.shader_state.shader_name = "gi/radeon_treelet_optimize";
#ifndef BOREAL_DEPLOY
			desc.shader_state.addDefine(L"TREELET_BUILD_STATS", L"1");
#endif
			desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, 2);
			for (uint32_t slot = 0; slot < 3; ++slot)
			{
				desc.resource_layout_state[slot + 1] = RootParameter::makeUAVDescriptor(slot);
			}
			shared_wide_treelet_pipeline = device.getPipelineStateManager().createPipelineState(desc);
			desc.shader_state.addDefine(L"TREELET_INIT", L"1");
			shared_wide_treelet_init_pipeline = device.getPipelineStateManager().createPipelineState(desc);
		}
		if (kSharedWideTreeletOptimization && (!shared_wide_treelet_init_pipeline || !shared_wide_treelet_pipeline))
		{
			return false;
		}
		const auto ready = [this]()
		{
			return shared_wide_allocate_pipeline && shared_wide_emit_pipeline &&
				(!kSharedWideSahBuild || (shared_wide_sah_init_pipeline && shared_wide_sah_plan_pipeline &&
					(!kSharedWideDepthFirstLayout || shared_wide_depth_first_links_pipeline)));
		};
		if (!ready())
		{
			ComputePipelineDesc desc{};
			desc.shader_state.shader_name = "gi/radeon_wide_build";
			desc.shader_state.addDefine(L"WIDE_LEAF_CLUSTERS", L"2");
			desc.shader_state.addDefine(L"WIDE_SHARED_BUILD", L"1");
			desc.shader_state.addDefine(L"WIDE_CONTIGUOUS_CHILDREN", L"1");
#ifndef BOREAL_DEPLOY
			desc.shader_state.addDefine(L"WIDE_BUILD_STATS", L"1");
#endif
			desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, 3);
			desc.resource_layout_state[1] = RootParameter::makeSRVDescriptor(0);
			for (uint32_t slot = 0; slot < 5; ++slot)
			{
				desc.resource_layout_state[slot + 2] = RootParameter::makeUAVDescriptor(slot);
			}
			if (kSharedWideSahBuild)
			{
				desc.shader_state.addDefine(L"WIDE_SAH_BUILD", L"1");
				desc.resource_layout_state[7] = RootParameter::makeUAVDescriptor(5);
				if (kSharedWideDepthFirstLayout)
				{
					desc.shader_state.addDefine(L"WIDE_DEPTH_FIRST_LAYOUT", L"1");
					ComputePipelineDesc links_desc = desc;
					links_desc.shader_state.addDefine(L"WIDE_DEPTH_FIRST_LINKS", L"1");
					shared_wide_depth_first_links_pipeline = device.getPipelineStateManager().createPipelineState(links_desc);
				}
				ComputePipelineDesc init_desc = desc;
				init_desc.shader_state.addDefine(L"WIDE_SAH_INIT", L"1");
				shared_wide_sah_init_pipeline = device.getPipelineStateManager().createPipelineState(init_desc);
				ComputePipelineDesc plan_desc = desc;
				plan_desc.shader_state.addDefine(L"WIDE_SAH_PLAN", L"1");
				shared_wide_sah_plan_pipeline = device.getPipelineStateManager().createPipelineState(plan_desc);
			}
			shared_wide_allocate_pipeline = device.getPipelineStateManager().createPipelineState(desc);
			desc.shader_state.addDefine(L"WIDE_EMIT", L"1");
			shared_wide_emit_pipeline = device.getPipelineStateManager().createPipelineState(desc);
		}
		return ready();
	}

	bool recordSharedWideBuild(D3D12CommandList& commands, IBuffer& binary_arena, SharedHierarchy& result,
		const SharedScenePlan& plan, const WideBuildScratch& scratch)
	{
		const auto& [addresses, counter, sah_plans] = scratch;
		const auto& geometries = plan.geometries;
		const auto& offsets = plan.binary_offsets;
		if (!commands.uploadBuffer(*result.wide_geometries, geometries.data(), geometries.size() * sizeof(SharedWideGeometry)))
		{
			return false;
		}
		using State = EResourceState;
		auto* native = commands.getD3D12CommandList();
		commands.transitionBuffer(*result.wide_arena, State::kCommon, State::kUnorderedAccess);
		commands.transitionBuffer(*result.wide_geometries, State::kShaderResource, State::kUnorderedAccess);
		commands.transitionBuffer(*addresses, State::kCommon, State::kUnorderedAccess);
		if (sah_plans)
		{
			commands.transitionBuffer(*sah_plans, State::kCommon, State::kUnorderedAccess);
		}
		{
			PROFILE_GPU(commands, "Build shared compressed BLAS");
			for (uint32_t i = 0; i < geometries.size(); ++i)
			{
				const SharedWideGeometry& geometry = geometries[i];
				const uint32_t zero[kSharedWideCounterCount]{};
				if (!commands.uploadBuffer(*counter, zero, sizeof(zero)))
				{
					return false;
				}
				commands.transitionBuffer(*counter, State::kShaderResource, State::kUnorderedAccess);
				const auto dispatch = [&](IPipelineState& pipeline, bool treelet = false)
				{
					commands.setPipelineState(pipeline);
					if (treelet)
					{
						native->SetComputeRootUnorderedAccessView(1, getAddress(binary_arena) + offsets[i]);
						native->SetComputeRootUnorderedAccessView(2, getAddress(*addresses));
						native->SetComputeRootUnorderedAccessView(3, getAddress(*counter));
					}
					else
					{
						native->SetComputeRootShaderResourceView(1, getAddress(binary_arena) + offsets[i]);
						native->SetComputeRootUnorderedAccessView(2, getAddress(*addresses));
						native->SetComputeRootUnorderedAccessView(3, getAddress(*result.wide_arena) +
							size_t{ geometry.node_offset } * kSharedWideNodeStride);
						native->SetComputeRootUnorderedAccessView(4, getAddress(*counter));
						native->SetComputeRootUnorderedAccessView(5, getAddress(*result.wide_arena) + result.wide_triangle_offset +
							size_t{ geometry.triangle_offset } * kSharedWideTriangleStride);
						native->SetComputeRootUnorderedAccessView(6, getAddress(*result.wide_geometries));
						if (sah_plans)
						{
							native->SetComputeRootUnorderedAccessView(7, getAddress(*sah_plans));
						}
					}
					constexpr uint32_t kMaxNodes = 128 * D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION;
					const uint32_t dispatch_count = std::max(1u, geometry.triangle_count - 1);
					for (uint32_t first = 0; first < dispatch_count;)
					{
						const uint32_t count = std::min(kMaxNodes, dispatch_count - first);
						const uint32_t constants[] = { geometry.triangle_count - 1, first, i };
						commands.setComputeRoot32BitConstants(0, treelet ? 2 : 3, constants);
						commands.dispatch((count + 127) / 128, 1, 1);
						first += count;
						commands.bufferUavBarrier(*counter);
						if (treelet)
						{
							commands.bufferUavBarrier(binary_arena);
							commands.bufferUavBarrier(*addresses);
						}
						else if (sah_plans)
						{
							commands.bufferUavBarrier(*sah_plans);
						}
					}
				};
				if (kSharedWideTreeletOptimization && geometry.triangle_count > 1)
				{
					PROFILE_GPU(commands, "Optimize binary treelets");
					// The shared-wide path consumes the temporary binary BLAS
					// arena once. Restructure it in place before SAH conversion.
					commands.transitionBuffer(binary_arena, State::kShaderResource, State::kUnorderedAccess);
					for (uint32_t pass = 0; pass < kSharedWideTreeletPasses; ++pass)
					{
						dispatch(*shared_wide_treelet_init_pipeline, true);
						dispatch(*shared_wide_treelet_pipeline, true);
					}
					commands.transitionBuffer(binary_arena, State::kUnorderedAccess, State::kShaderResource);
				}
				if (sah_plans)
				{
					PROFILE_GPU(commands, "SAH wide plan");
					dispatch(*shared_wide_sah_init_pipeline);
					dispatch(*shared_wide_sah_plan_pipeline);
				}
				if (sah_plans && kSharedWideDepthFirstLayout)
				{
					PROFILE_GPU(commands, "Depth-first wide links");
					dispatch(*shared_wide_depth_first_links_pipeline);
				}
				dispatch(*shared_wide_allocate_pipeline);
				commands.bufferUavBarrier(*addresses);
				dispatch(*shared_wide_emit_pipeline);
				commands.bufferUavBarrier(*addresses);
				commands.bufferUavBarrier(*result.wide_arena);
				commands.bufferUavBarrier(*result.wide_geometries);
				if (result.wide_counts_readback)
				{
					commands.transitionBuffer(*counter, State::kUnorderedAccess, State::kCopySrc);
					native->CopyBufferRegion(static_cast<D3D12Buffer&>(*result.wide_counts_readback).getResource(),
						size_t{ i } * sizeof(zero), static_cast<D3D12Buffer&>(*counter).getResource(), 0, sizeof(zero));
					commands.transitionBuffer(*counter, State::kCopySrc, State::kCommon);
				}
				else
				{
					commands.transitionBuffer(*counter, State::kUnorderedAccess, State::kCommon);
				}
			}
		}
		commands.transitionBuffer(*addresses, State::kUnorderedAccess, State::kCommon);
		if (sah_plans)
		{
			commands.transitionBuffer(*sah_plans, State::kUnorderedAccess, State::kCommon);
		}
		commands.transitionBuffer(*result.wide_arena, State::kUnorderedAccess, State::kShaderResource);
		commands.transitionBuffer(*result.wide_geometries, State::kUnorderedAccess, State::kShaderResource);
		return true;
	}

	bool recordSharedScene(D3D12CommandList& commands, IBuffer& binary_arena, RegisteredScene& scene, SharedScenePlan& plan)
	{
		scene.hierarchy = std::make_unique<SharedHierarchy>(device.getResourceManager());
		SharedHierarchy& result = *scene.hierarchy;
		if (!allocateSharedHierarchy(result, plan))
		{
			return false;
		}
		WideBuildScratch scratch;
		if (scene.shared_wide && !allocateWideScratch(plan.max_triangles, scratch))
		{
			return false;
		}
		if (!commands.uploadBuffer(*result.roots, plan.roots.data(), plan.roots.size() * sizeof(SharedBlasInstance)))
		{
			return false;
		}
		if (scene.shared_wide)
		{
			if (!recordSharedWideBuild(commands, binary_arena, result, plan, scratch))
			{
				return false;
			}
		}
		else
		{
			result.shared_blas = &binary_arena;
		}

		using State = EResourceState;
		commands.transitionBuffer(*result.nodes, State::kCommon, State::kUnorderedAccess);
		const bool ready = buildAlternateRoots(commands, result, scene.first_world_instance, getAddress(*result.roots));
		commands.transitionBuffer(*result.nodes, State::kUnorderedAccess, State::kCommon);
		commands.transitionBuffer(*result.roots, State::kShaderResource, State::kCommon);
		if (scene.shared_wide)
		{
			commands.transitionBuffer(*result.wide_arena, State::kShaderResource, State::kCommon);
			commands.transitionBuffer(*result.wide_geometries, State::kShaderResource, State::kCommon);
		}
		if (!ready)
		{
			return false;
		}
		if (scene.shared_wide)
		{
			LOG_INFO("Radeon Rays", "Shared compressed BLAS arena: {} bytes, {} unique geometries, {} reserved wide nodes.",
				result.wide_arena->getDesc().size, plan.geometries.size(), plan.wide_node_capacity);
			result.wide_roots = std::move(plan.roots);
			if (result.wide_counts_readback)
			{
				result.wide_build_geometries = std::move(plan.geometries);
			}
		}
		else
		{
			LOG_INFO("Radeon Rays", "Shared BLAS arena: {} bytes, alternate TLAS capacity {} nodes.",
				binary_arena.getDesc().size, result.nodes->getDesc().size / kRadeonNodeStride);
		}
		return true;
	}


	bool prepareSharedTracePipelines(bool shared_wide, bool world_only, bool direct)
	{
		for (const bool closest : { false, true })
		{
			for (const bool indirect : { false, true })
			{
				IPipelineState* pipeline = shared_wide ? prepareSharedWideTrace(closest, indirect, world_only, false) :
					prepareSharedTrace(closest, indirect, world_only, false, direct);
				if (!pipeline)
				{
					return false;
				}
			}
		}
		return true;
	}

	void pollWideCounts(SharedHierarchy& hierarchy)
	{
		if (!hierarchy.wide_counts_readback || hierarchy.wide_counts_fence == 0 ||
			!device.isDirectQueueComplete(hierarchy.wide_counts_fence))
		{
			return;
		}
		std::vector<std::array<uint32_t, kSharedWideCounterCount>> counts(hierarchy.wide_build_geometries.size());
		if (!hierarchy.wide_counts_readback->read(counts.data(), counts.size() * sizeof(counts[0])))
		{
			return;
		}
#ifndef BOREAL_DEPLOY
		uint32_t nodes = 0;
		uint32_t leaves = 0;
		uint32_t violations = 0;
		uint32_t sah_count = 0;
		uint32_t sah_fallbacks = 0;
		uint32_t sah_incomplete = 0;
		uint64_t treelet_rewrites = 0;
		uint32_t treelet_passes = 0;
		for (const auto& count : counts)
		{
			nodes += count[0];
			leaves += count[2] + 1 - count[0];
			violations += count[3];
			sah_count += count[4] == kSahPlanReady;
			sah_fallbacks += count[4] == kSahPlanCapacityFallback;
			sah_incomplete += count[4] == kSahPlanIncomplete;
			treelet_rewrites += count[5];
			treelet_passes += count[6];
		}
		if (kSharedWideTreeletOptimization)
		{
			LOG_INFO("Radeon Rays", "Treelet optimization: {} restructures in {} completed BLAS passes.", treelet_rewrites, treelet_passes);
		}
		if (kSharedWideSahBuild)
		{
			LOG_INFO("Radeon Rays", "SAH wide plan: {} optimized BLASes, {} capacity fallbacks.", sah_count, sah_fallbacks);
			if (sah_incomplete != 0)
			{
				LOG_WARNING("Radeon Rays", "Incomplete SAH plans: {} BLASes used fixed-depth conversion.", sah_incomplete);
			}
		}
		if (violations != 0)
		{
			LOG_WARNING("Radeon Rays", "Shared wide BLAS layout has {} invalid child groups or encodings.", violations);
		}
		else
		{
			LOG_INFO("Radeon Rays", "Shared wide BLAS layout validated: {} wide nodes, all compact child references match.", nodes);
		}
		hierarchy.wide_nodes = nodes;
		hierarchy.wide_leaves = leaves;

#endif
		// Allocation counters are independent of the optional traversal statistics.
		const size_t reserved_nodes = hierarchy.wide_triangle_offset / kSharedWideNodeStride;
		hierarchy.wide_node_counts.reserve(counts.size());
		for (size_t i = 0; i < counts.size(); ++i)
		{
			const auto& geometry = hierarchy.wide_build_geometries[i];
			const size_t end = i + 1 < counts.size() ? hierarchy.wide_build_geometries[i + 1].node_offset : reserved_nodes;
			const uint32_t triangle_count = geometry.triangle_count == 1 ? 0 : geometry.triangle_count;
			if (counts[i][0] > end - geometry.node_offset || counts[i][1] != triangle_count || counts[i][3] != 0)
			{
				hierarchy.wide_node_counts.clear();
				hierarchy.wide_build_geometries.clear();
				LOG_WARNING("Radeon Rays", "Shared wide BLAS compaction skipped because build counters are invalid.");
				break;
			}
			hierarchy.wide_node_counts.push_back(counts[i][0]);
		}
		hierarchy.resources.releaseBuffer(*hierarchy.wide_counts_readback);
		hierarchy.wide_counts_readback = nullptr;
	}

	void tryCompactWideArena(D3D12CommandList& commands, SharedHierarchy& hierarchy)
	{
		pollWideCounts(hierarchy);
		if (hierarchy.wide_node_counts.empty() || hierarchy.wide_compaction_attempt_fence == last_fence)
		{
			return;
		}
		hierarchy.wide_compaction_attempt_fence = last_fence;

		std::vector<uint32_t> node_offsets;
		node_offsets.reserve(hierarchy.wide_node_counts.size());
		uint32_t node_count = 0;
		for (const uint32_t count : hierarchy.wide_node_counts)
		{
			node_offsets.push_back(node_count);
			node_count += count;
		}

		const size_t previous_size = hierarchy.wide_arena->getDesc().size;
		const size_t triangle_bytes = previous_size - hierarchy.wide_triangle_offset;
		const size_t triangle_offset = size_t{ node_count } * kSharedWideNodeStride;
		const size_t compact_size = triangle_offset + triangle_bytes;
		auto& resources = hierarchy.resources;
		if (compact_size == previous_size)
		{
			hierarchy.wide_build_geometries.clear();
			hierarchy.wide_node_counts.clear();
			return;
		}

		IBuffer* arena = resources.createBuffer({ compact_size, 0, sizeof(uint32_t),
			EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess });
		IBuffer* roots = resources.createBuffer(hierarchy.roots->getDesc());
		if (!arena || !roots)
		{
			for (IBuffer* buffer : { arena, roots })
			{
				if (buffer)
				{
					resources.releaseBuffer(*buffer);
				}
			}
			return;
		}
		SET_RENDER_OBJECT_DEBUG_NAME(*arena, "RadeonSharedWideBLASCompacted");
		SET_RENDER_OBJECT_DEBUG_NAME(*roots, "RadeonSharedWideInstancesCompacted");

		// Child and TLAS addresses are BLAS-local. Only instance arena offsets change.
		std::vector<SharedBlasInstance> relocated_roots = hierarchy.wide_roots;
		for (SharedBlasInstance& root : relocated_roots)
		{
			root.padding[0] = node_offsets[root.node_offset];
		}
		if (!commands.uploadBuffer(*roots, relocated_roots.data(), relocated_roots.size() * sizeof(SharedBlasInstance)))
		{
			resources.releaseBuffer(*arena);
			resources.releaseBuffer(*roots);
			return;
		}

		PROFILE_GPU(commands, "Compact shared BLAS arena");
		using State = EResourceState;
		auto* native = commands.getD3D12CommandList();
		auto* old_resource = static_cast<D3D12Buffer&>(*hierarchy.wide_arena).getResource();
		auto* new_resource = static_cast<D3D12Buffer&>(*arena).getResource();
		commands.transitionBuffer(*roots, State::kShaderResource, State::kCommon);
		commands.transitionBuffer(*hierarchy.wide_arena, State::kCommon, State::kCopySrc);
		commands.transitionBuffer(*arena, State::kCommon, State::kCopyDest);
		for (size_t i = 0; i < hierarchy.wide_node_counts.size(); ++i)
		{
			const size_t bytes = size_t{ hierarchy.wide_node_counts[i] } * kSharedWideNodeStride;
			if (bytes != 0)
			{
				native->CopyBufferRegion(new_resource, size_t{ node_offsets[i] } * kSharedWideNodeStride,
					old_resource, size_t{ hierarchy.wide_build_geometries[i].node_offset } * kSharedWideNodeStride, bytes);
			}
		}
		native->CopyBufferRegion(new_resource, triangle_offset, old_resource, hierarchy.wide_triangle_offset, triangle_bytes);
		commands.transitionBuffer(*hierarchy.wide_arena, State::kCopySrc, State::kCommon);
		commands.transitionBuffer(*arena, State::kCopyDest, State::kCommon);

		// Keep the source resources alive until the direct-queue copy has completed.
		for (IBuffer* buffer : { hierarchy.wide_arena, hierarchy.roots })
		{
			retired_scratch.push_back({ buffer });
		}
		hierarchy.wide_arena = arena;
		hierarchy.roots = roots;
		hierarchy.wide_roots = std::move(relocated_roots);
		hierarchy.wide_triangle_offset = triangle_offset;
#ifndef BOREAL_DEPLOY
		const auto desc = new_resource->GetDesc();
		const auto metadata = static_cast<const D3D12Buffer&>(*hierarchy.wide_geometries).getResource()->GetDesc();
		hierarchy.wide_memory = { compact_size + hierarchy.wide_geometries->getDesc().size,
			device.getD3D12Device()->GetResourceAllocationInfo(0, 1, &desc).SizeInBytes +
			device.getD3D12Device()->GetResourceAllocationInfo(0, 1, &metadata).SizeInBytes };
		hierarchy.wide_record_capacity = node_count;
#endif
		hierarchy.wide_build_geometries.clear();
		hierarchy.wide_node_counts.clear();
		LOG_INFO("Radeon Rays", "Shared wide BLAS compacted from {} to {} bytes ({} wide nodes).",
			previous_size, compact_size, node_count);
	}

	IPipelineState* prepareSharedWideTrace(bool closest_hit, bool indirect, bool world_only, bool sample_traversal)
	{
		const size_t index = (closest_hit ? 0u : 1u) | (indirect ? 2u : 0u) | (world_only ? 4u : 0u) |
			(sample_traversal ? 8u : 0u);
		auto*& pipeline = shared_wide_trace_pipelines[index];
		if (!pipeline)
		{
			ComputePipelineDesc desc{};
			desc.shader_state.shader_name = "gi/radeon_shared_wide_trace";
			if (!closest_hit)
			{
				desc.shader_state.addDefine(L"RAY_TRACE_ANY", L"1");
			}
			if (indirect)
			{
				desc.shader_state.addDefine(L"RAY_TRACE_INDIRECT", L"1");
			}
			if (world_only)
			{
				desc.shader_state.addDefine(L"RAY_TRACE_WORLD_SPACE_ONLY", L"1");
			}
			desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, 4);
			for (uint32_t slot = 0; slot < 4; ++slot)
			{
				desc.resource_layout_state[slot + 1] = RootParameter::makeSRVDescriptor(slot);
			}
			for (uint32_t slot = 0; slot < 5; ++slot)
			{
				desc.resource_layout_state[slot + 5] = RootParameter::makeUAVDescriptor(slot);
			}
			if (sample_traversal)
			{
				desc.shader_state.addDefine(L"RAY_TRACE_SAMPLE_TRAVERSAL", L"1");
				desc.resource_layout_state[10] = RootParameter::makeUAVDescriptor(5);
			}
			pipeline = device.getPipelineStateManager().createPipelineState(desc);
		}
		return pipeline;
	}

	void dispatchSharedWideTrace(D3D12CommandList& commands, IPipelineState& pipeline, const RegisteredScene& scene, IBuffer& geometry,
		IBuffer& rays, IBuffer& hits, IBuffer& scratch, IBuffer* active_count, uint32_t count, size_t ray_offset, size_t hit_offset,
		bool sample_traversal)
	{
		using State = EResourceState;
		const auto& hierarchy = *scene.hierarchy;
		for (IBuffer* buffer : { hierarchy.nodes, hierarchy.roots, hierarchy.wide_arena })
		{
			commands.transitionBuffer(*buffer, State::kCommon, State::kShaderResource);
		}
		commands.setPipelineState(pipeline);
		auto* native = commands.getD3D12CommandList();
		const uint32_t constants[] = { count, scene.first_world_instance, hierarchy.shared_node_bits, scene.instance_count };
		commands.setComputeRoot32BitConstants(0, 4, constants);
		native->SetComputeRootShaderResourceView(1, getAddress(*hierarchy.nodes));
		native->SetComputeRootShaderResourceView(2, getAddress(*hierarchy.roots));
		native->SetComputeRootShaderResourceView(3, getAddress(*hierarchy.wide_arena));
		native->SetComputeRootShaderResourceView(4, getAddress(*hierarchy.wide_arena) + hierarchy.wide_triangle_offset);
		native->SetComputeRootUnorderedAccessView(5, getAddress(geometry) + getSceneTransformOffset(scene.instance_count));
		native->SetComputeRootUnorderedAccessView(6, getAddress(active_count ? *active_count : scratch));
		native->SetComputeRootUnorderedAccessView(7, getAddress(rays) + ray_offset);
		native->SetComputeRootUnorderedAccessView(8, getAddress(hits) + hit_offset);
		native->SetComputeRootUnorderedAccessView(9, getAddress(scratch));
#ifndef BOREAL_DEPLOY
		if (sample_traversal)
		{
			commands.bufferUavBarrier(*stats_buffer);
			native->SetComputeRootUnorderedAccessView(10, getAddress(*stats_buffer) + size_t{ kRayStageCount } * 16);
		}
#endif
		commands.dispatch((count + kRadeonSceneTraceGroupSize - 1) / kRadeonSceneTraceGroupSize, 1, 1);
		for (IBuffer* buffer : { hierarchy.nodes, hierarchy.roots, hierarchy.wide_arena })
		{
			commands.transitionBuffer(*buffer, State::kShaderResource, State::kCommon);
		}
		commands.bufferUavBarrier(hits);
		commands.bufferUavBarrier(scratch);
	}

	IPipelineState* prepareSharedTrace(bool closest_hit, bool indirect, bool world_only, bool sample_traversal, bool shared_direct)
	{
		const size_t index = (closest_hit ? 0u : 1u) | (indirect ? 2u : 0u) | (world_only ? 4u : 0u) |
			(sample_traversal ? 8u : 0u) | (shared_direct ? 16u : 0u);
		if (!shared_trace_attempted[index])
		{
			shared_trace_attempted[index] = true;
			ComputePipelineDesc desc{};
			desc.shader_state.shader_name = "gi/radeon_scene_trace";
			if (!closest_hit)
			{
				desc.shader_state.addDefine(L"RAY_TRACE_ANY", L"1");
			}
			if (indirect)
			{
				desc.shader_state.addDefine(L"RAY_TRACE_INDIRECT", L"1");
			}
			if (world_only)
			{
				desc.shader_state.addDefine(L"RAY_TRACE_WORLD_SPACE_ONLY", L"1");
			}
			if (shared_direct)
			{
				desc.shader_state.addDefine(L"RAY_TRACE_SHARED_DIRECT", L"1");
			}
			desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, shared_direct ? 3 : 2);
			for (uint32_t slot = 0; slot < 6; ++slot)
			{
				desc.resource_layout_state[slot + 1] = RootParameter::makeUAVDescriptor(slot);
			}
			desc.resource_layout_state[1] = RootParameter::makeSRVDescriptor(0);
			desc.resource_layout_state[7] = RootParameter::makeSRVDescriptor(1);
			desc.resource_layout_state[8] = RootParameter::makeSRVDescriptor(2);
			if (sample_traversal)
			{
				desc.shader_state.addDefine(L"RAY_TRACE_SAMPLE_TRAVERSAL", L"1");
				desc.resource_layout_state[9] = RootParameter::makeUAVDescriptor(6);
			}
			shared_trace_pipelines[index] = device.getPipelineStateManager().createPipelineState(desc);
			if (!shared_trace_pipelines[index])
			{
				LOG_WARNING("Radeon Rays", "Could not compile shared BLAS traversal variant.");
			}
		}
		return shared_trace_pipelines[index];
	}

	void dispatchSharedTrace(D3D12CommandList& commands, IPipelineState& pipeline, const RegisteredScene& scene, IBuffer& geometry,
		IBuffer& rays, IBuffer& hits, IBuffer& scratch, IBuffer* active_count, uint32_t count, size_t ray_offset, size_t hit_offset,
		bool sample_traversal)
	{
		using State = EResourceState;
		commands.setPipelineState(pipeline);
		auto* native = commands.getD3D12CommandList();
		const auto geometry_address = getAddress(geometry);
		const SharedHierarchy& hierarchy = *scene.hierarchy;
		commands.transitionBuffer(*hierarchy.nodes, State::kCommon, State::kShaderResource);
		commands.transitionBuffer(*hierarchy.roots, State::kCommon, State::kShaderResource);
		commands.transitionBuffer(*hierarchy.shared_blas, State::kCommon, State::kShaderResource);
		const uint32_t constants[] = { count, scene.first_world_instance, hierarchy.shared_node_bits };
		commands.setComputeRoot32BitConstants(0, hierarchy.shared_node_bits ? 3 : 2, constants);
		native->SetComputeRootShaderResourceView(1, getAddress(*hierarchy.nodes));
		native->SetComputeRootShaderResourceView(7, getAddress(*hierarchy.roots));
		native->SetComputeRootShaderResourceView(8, getAddress(*hierarchy.shared_blas));
		native->SetComputeRootUnorderedAccessView(2, geometry_address + getSceneTransformOffset(scene.instance_count));
		native->SetComputeRootUnorderedAccessView(3, getAddress(active_count ? *active_count : scratch));
		native->SetComputeRootUnorderedAccessView(4, getAddress(rays) + ray_offset);
		native->SetComputeRootUnorderedAccessView(5, getAddress(hits) + hit_offset);
		native->SetComputeRootUnorderedAccessView(6, getAddress(scratch));
#ifndef BOREAL_DEPLOY
		if (sample_traversal)
		{
			commands.bufferUavBarrier(*stats_buffer);
			native->SetComputeRootUnorderedAccessView(9, getAddress(*stats_buffer) + size_t{ kRayStageCount } * 16);
		}
#endif
		commands.dispatch((count + kRadeonSceneTraceGroupSize - 1) / kRadeonSceneTraceGroupSize, 1, 1);
		commands.transitionBuffer(*hierarchy.nodes, State::kShaderResource, State::kCommon);
		commands.transitionBuffer(*hierarchy.roots, State::kShaderResource, State::kCommon);
		commands.transitionBuffer(*hierarchy.shared_blas, State::kShaderResource, State::kCommon);
		commands.bufferUavBarrier(hits);
		commands.bufferUavBarrier(scratch);
	}

	bool prepareSceneRemap()
	{
		if (!scene_remap_pipeline)
		{
			ComputePipelineDesc desc{};
			desc.shader_state.shader_name = "gi/ray_scene_hits";
			desc.resource_layout_state[0] = RootParameter::makeSRVDescriptor(0);
			desc.resource_layout_state[1] = RootParameter::makeUAVDescriptor(0);
			desc.resource_layout_state[2] = RootParameter::makeConstants32Bits(0, 3);
			desc.resource_layout_state[3] = RootParameter::makeSRVDescriptor(1);
			scene_remap_pipeline = device.getPipelineStateManager().createPipelineState(desc);
		}
		return scene_remap_pipeline != nullptr;
	}

	void remapSceneHits(D3D12CommandList& commands, const RegisteredScene& scene, IBuffer& hits, uint32_t count, size_t offset)
	{
		PROFILE_GPU(commands, "Remap TLAS hits");
		using State = EResourceState;
		commands.bufferUavBarrier(hits);
		commands.transitionBuffer(*scene.hit_remap, State::kCommon, State::kShaderResource);
		if (scene.primitive_remap)
		{
			commands.transitionBuffer(*scene.primitive_remap, State::kCommon, State::kShaderResource);
		}
		commands.setPipelineState(*scene_remap_pipeline);
		auto* native = commands.getD3D12CommandList();
		native->SetComputeRootShaderResourceView(0, getAddress(*scene.hit_remap));
		native->SetComputeRootUnorderedAccessView(1, getAddress(hits) + offset);
		native->SetComputeRootShaderResourceView(3, getAddress(scene.primitive_remap ? *scene.primitive_remap : *scene.hit_remap));
		const uint32_t primitive_count = scene.primitive_remap ? static_cast<uint32_t>(scene.primitive_remap->getDesc().size / 4) : 0;
		const uint32_t constants[] = { count, scene.instance_count, primitive_count };
		commands.setComputeRoot32BitConstants(2, 3, constants);
		commands.dispatch((count + 63) / 64, 1, 1);
		commands.bufferUavBarrier(hits);
		commands.transitionBuffer(*scene.hit_remap, State::kShaderResource, State::kCommon);
		if (scene.primitive_remap)
		{
			commands.transitionBuffer(*scene.primitive_remap, State::kShaderResource, State::kCommon);
		}
	}

	~Impl()
	{
		if (last_fence != 0)
		{
			device.waitForDirectQueue(last_fence);
		}
		auto& resources = device.getResourceManager();
		for (const RetiredScratch& scratch : retired_scratch)
		{
			resources.releaseBuffer(*scratch.buffer);
		}
		if (trace_scratch)
		{
			resources.releaseBuffer(*trace_scratch);
		}
		for (IBuffer* buffer : compaction.all())
		{
			if (buffer)
			{
				resources.releaseBuffer(*buffer);
			}
		}
		if (sort_buckets)
		{
			resources.releaseBuffer(*sort_buckets);
		}
		for (IBuffer* buffer : shadow_cache.all())
		{
			if (buffer)
			{
				resources.releaseBuffer(*buffer);
			}
		}
#ifndef BOREAL_DEPLOY
		for (const auto& readback : stats_readbacks)
		{
			if (readback.buffer)
			{
				resources.releaseBuffer(*readback.buffer);
			}
		}
		if (stats_buffer)
		{
			resources.releaseBuffer(*stats_buffer);
		}
#endif
		for (const auto& stream : streams)
		{
			release_list(context, stream.handle);
		}
		registered_scenes.clear();
		if (context)
		{
			destroy_context(context);
		}
		if (module)
		{
			FreeLibrary(module);
		}
	}

	D3D12RenderDevice& device;
	HMODULE module = nullptr;
	RRContext context = nullptr;
	uint64_t last_fence = 0;
	std::vector<Stream> streams;
	IBuffer* trace_scratch = nullptr;
	uint32_t trace_scratch_capacity = 0;
	std::vector<RetiredScratch> retired_scratch;
	ERayCompactionMode compaction_mode = ERayCompactionMode::kDisabled;
	ERaySortingMode sorting_mode = ERaySortingMode::kDisabled;
	math::AABB sorting_bounds;
	IBuffer* sort_buckets = nullptr;
	IPipelineState* sort_histogram_pipeline = nullptr;
	IPipelineState* sort_prefix_pipeline = nullptr;
	IPipelineState* sort_pack_pipeline = nullptr;
	bool sorting_pipeline_attempted = false;
	CompactionBuffers compaction;
	IPipelineState* compaction_pipeline = nullptr;
	IPipelineState* scatter_pipeline = nullptr;
	bool compaction_pipeline_attempted = false;
	bool reuse_shadow_visibility = false;
	ShadowCache shadow_cache;
	IPipelineState* cache_claim_pipeline = nullptr;
	IPipelineState* cache_pack_pipeline = nullptr;
	IPipelineState* cache_scatter_pipeline = nullptr;
	bool cache_pipeline_attempted = false;
	decltype(&rrCreateContextDX) create_context = nullptr;
	decltype(&rrDestroyContext) destroy_context = nullptr;
	decltype(&rrGetDevicePtrFromD3D12Resource) wrap_buffer = nullptr;
	decltype(&rrReleaseDevicePtr) release_buffer = nullptr;
	decltype(&rrGetCommandStreamFromD3D12CommandList) wrap_list = nullptr;
	decltype(&rrReleaseExternalCommandStream) release_list = nullptr;
	decltype(&rrGetTraceMemoryRequirements) trace_sizes = nullptr;
	decltype(&rrGetGeometryBuildMemoryRequirements) build_sizes = nullptr;
	decltype(&rrCmdBuildGeometry) build = nullptr;
	decltype(&rrCmdIntersect) trace = nullptr;
	decltype(&rrGetSceneBuildMemoryRequirements) scene_build_sizes = nullptr;
	decltype(&rrCmdBuildScene) build_scene = nullptr;
	std::unordered_map<IBuffer*, RegisteredScene> registered_scenes;
	std::unordered_map<IBuffer*, std::unique_ptr<D3D12WideBvh>> wide_scenes;
	IPipelineState* scene_remap_pipeline = nullptr;
	bool prune_wide_pending = false;
	std::array<IPipelineState*, 32> shared_trace_pipelines{};
	std::array<bool, 32> shared_trace_attempted{};
	IPipelineState* shared_root_pipeline = nullptr;
	IPipelineState* shared_direct_root_pipeline = nullptr;
	IPipelineState* shared_wide_root_pipeline = nullptr;
	IPipelineState* shared_wide_refit_pipeline = nullptr;
	IPipelineState* surface_update_pipeline = nullptr;
	IPipelineState* shared_wide_allocate_pipeline = nullptr;
	IPipelineState* shared_wide_emit_pipeline = nullptr;
	IPipelineState* shared_wide_treelet_init_pipeline = nullptr;
	IPipelineState* shared_wide_treelet_pipeline = nullptr;
	IPipelineState* shared_wide_sah_init_pipeline = nullptr;
	IPipelineState* shared_wide_sah_plan_pipeline = nullptr;
	IPipelineState* shared_wide_depth_first_links_pipeline = nullptr;
	std::array<IPipelineState*, 16> shared_wide_trace_pipelines{};

#ifndef BOREAL_DEPLOY
	struct StatsReadback
	{
		IBuffer* buffer = nullptr;
		FenceValue fence = 0;
		RayTraceStats stats;
	};

	bool beginTraceCounters(D3D12CommandList& commands);
	void countRays(D3D12CommandList& commands, IBuffer& rays, IBuffer& hits, uint32_t count, bool closest_hit, ERayTraceStage stage,
		uint32_t first_ray, bool cached, uint32_t compact_offset, IBuffer* csm_results);
	void collectStats();

	std::array<StatsReadback, kBackBufferCount> stats_readbacks;
	std::optional<RayTraceStats> latest_stats;
	StatsReadback* active_stats = nullptr;
	IBuffer* stats_buffer = nullptr;
	IPipelineState* stats_pipeline = nullptr;
	bool stats_pipeline_attempted = false;
	bool stats_written = false;
	bool sample_traversal_enabled = false;
#endif
};

#ifndef BOREAL_DEPLOY
void D3D12RadeonRays::Impl::collectStats()
{
	for (auto& readback : stats_readbacks)
	{
		if (readback.fence == 0 || !device.isDirectQueueComplete(readback.fence))
		{
			continue;
		}
		if (readback.stats.frame != 0 && (!latest_stats || latest_stats->frame < readback.stats.frame))
		{
			TraceGpuCounts counts{};
			if (readback.buffer->read(counts.data(), sizeof(counts)))
			{
				for (uint32_t index = 0; index < kRayStageCount; ++index)
				{
					readback.stats.stages[index].valid = counts[index][0];
					readback.stats.stages[index].hits = counts[index][1];
					readback.stats.stages[index].traced = counts[index][2];
					readback.stats.stages[index].csm_resolved = counts[index][3];
				}
				const auto& closest = counts[kRayStageCount];
				const auto& any = counts[kRayStageCount + 1];
				readback.stats.closest = { closest[0], closest[1], closest[2], closest[3] };
				readback.stats.any = { any[0], any[1], any[2], any[3] };
				latest_stats = readback.stats;
			}
		}
		readback.fence = 0;
	}
}


void D3D12RadeonRays::beginStats(bool enabled, uint64_t frame, bool sample_traversal)
{
	auto& stats = *impl_;
	stats.sample_traversal_enabled = enabled && sample_traversal;
	if (!enabled)
	{
		stats.latest_stats.reset();
		for (auto& readback : stats.stats_readbacks)
		{
			readback.stats.frame = 0;
		}
		return;
	}

	stats.collectStats();
	if (!stats.stats_pipeline_attempted)
	{
		stats.stats_pipeline_attempted = true;
		ComputePipelineDesc desc{};
		desc.shader_state.shader_name = "gi/ray_trace_stats";
		desc.resource_layout_state[0] = RootParameter::makeSRVDescriptor(0);
		desc.resource_layout_state[1] = RootParameter::makeSRVDescriptor(1);
		desc.resource_layout_state[2] = RootParameter::makeSRVDescriptor(2);
		desc.resource_layout_state[3] = RootParameter::makeUAVDescriptor(0);
		desc.resource_layout_state[4] = RootParameter::makeConstants32Bits(0, 5);
		desc.resource_layout_state[5] = RootParameter::makeSRVDescriptor(3);
		stats.stats_pipeline = stats.device.getPipelineStateManager().createPipelineState(desc);
	}
	if (!stats.stats_pipeline)
	{
		return;
	}
	auto& resources = stats.device.getResourceManager();
	if (!stats.stats_buffer)
	{
		stats.stats_buffer = resources.createBuffer({ sizeof(TraceGpuCounts), 0, 16,
			EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess });
	}
	if (!stats.stats_buffer)
	{
		return;
	}
	for (auto& readback : stats.stats_readbacks)
	{
		if (readback.fence != 0)
		{
			continue;
		}
		if (!readback.buffer)
		{
			readback.buffer = resources.createBuffer({ sizeof(TraceGpuCounts), 0, 0, EBufferUsage::kCpuRead });
		}
		if (readback.buffer)
		{
			readback.stats = { frame };
			stats.active_stats = &readback;
			break;
		}
	}
}


bool D3D12RadeonRays::Impl::beginTraceCounters(D3D12CommandList& commands)
{
	if (!active_stats)
	{
		return false;
	}
	if (!stats_written)
	{
		const TraceGpuCounts zero{};
		if (!commands.uploadBuffer(*stats_buffer, zero.data(), sizeof(zero)))
		{
			active_stats = nullptr;
			return false;
		}
		commands.transitionBuffer(*stats_buffer, EResourceState::kShaderResource, EResourceState::kUnorderedAccess);
		stats_written = true;
	}
	return true;
}


void D3D12RadeonRays::Impl::countRays(D3D12CommandList& commands, IBuffer& rays, IBuffer& hits, uint32_t count, bool closest_hit,
	ERayTraceStage stage, uint32_t first_ray, bool cached, uint32_t compact_offset, IBuffer* csm_results)
{
	if (!active_stats || count == 0)
	{
		return;
	}

	PROFILE_GPU(commands, "Ray trace counters");
	using State = EResourceState;
	commands.transitionBuffer(rays, State::kUnorderedAccess, State::kShaderResource);
	commands.transitionBuffer(hits, State::kUnorderedAccess, State::kShaderResource);
	if (cached)
	{
		commands.transitionBuffer(*compaction.indices, State::kCommon, State::kShaderResource);
	}
	if (csm_results)
	{
		commands.transitionBuffer(*csm_results, State::kCommon, State::kShaderResource);
	}
	commands.setPipelineState(*stats_pipeline);
	auto* native = commands.getD3D12CommandList();
	native->SetComputeRootShaderResourceView(0, getAddress(rays) + uint64_t{first_ray} * rays.getDesc().stride);
	native->SetComputeRootShaderResourceView(1, getAddress(hits) + uint64_t{first_ray} * hits.getDesc().stride);
	const auto cache_address = cached ? getAddress(*compaction.indices) + uint64_t{ compact_offset } * sizeof(uint32_t) : getAddress(rays);
	native->SetComputeRootShaderResourceView(2, cache_address);
	native->SetComputeRootUnorderedAccessView(3, getAddress(*stats_buffer));
	native->SetComputeRootShaderResourceView(5, getAddress(csm_results ? *csm_results : rays));

	commands.bufferUavBarrier(*stats_buffer);
	const auto row = static_cast<uint32_t>(stage);
	const uint32_t constants[] = { count, row, closest_hit ? 1u : 0u, cached ? 1u : 0u, csm_results ? 1u : 0u };
	commands.setComputeRoot32BitConstants(4, 5, constants);
	commands.dispatch((count + 1023) / 1024, 1, 1);
	active_stats->stats.stages[row].submitted += count;

	commands.transitionBuffer(rays, State::kShaderResource, State::kUnorderedAccess);
	commands.transitionBuffer(hits, State::kShaderResource, State::kUnorderedAccess);
	if (csm_results)
	{
		commands.transitionBuffer(*csm_results, State::kShaderResource, State::kCommon);
	}
	if (cached)
	{
		commands.transitionBuffer(*compaction.indices, State::kShaderResource, State::kCommon);
	}
}


void D3D12RadeonRays::finishStats()
{
	auto& stats = *impl_;
	if (!stats.stats_written)
	{
		if (stats.active_stats)
		{
			stats.active_stats = nullptr;
			stats.latest_stats.reset();
			for (auto& readback : stats.stats_readbacks)
			{
				readback.stats.frame = 0;
			}
		}
		return;
	}

	using State = EResourceState;
	auto& commands = stats.device.acquireCommandList(ECommandListType::kDirect, "Read back ray trace counters");
	commands.transitionBuffer(*stats.stats_buffer, State::kUnorderedAccess, State::kCopySrc);
	commands.copyBufferToReadback(*stats.stats_buffer, *stats.active_stats->buffer, sizeof(TraceGpuCounts));
	commands.transitionBuffer(*stats.stats_buffer, State::kCopySrc, State::kCommon);
	stats.device.submitCommandList(commands);
	stats.stats_written = false;
}


const std::optional<RayTraceStats>& D3D12RadeonRays::getStats() const
{
	return impl_->latest_stats;
}

BvhMemoryStats D3D12RadeonRays::getBufferMemory(const IBuffer& buffer) const
{
	const auto desc = static_cast<const D3D12Buffer&>(buffer).getResource()->GetDesc();
	const auto allocation = impl_->device.getD3D12Device()->GetResourceAllocationInfo(0, 1, &desc);
	return { buffer.getDesc().size, allocation.SizeInBytes };
}

void D3D12RadeonRays::fillBvhStats(IBuffer& geometry, BvhStats& stats) const
{
	const auto wide = impl_->wide_scenes.find(&geometry);
	if (wide != impl_->wide_scenes.end())
	{
		wide->second->fillStats(stats);
	}
	const auto scene = impl_->registered_scenes.find(&geometry);
	if (scene != impl_->registered_scenes.end() && scene->second.ready && scene->second.hierarchy)
	{
		const auto& hierarchy = *scene->second.hierarchy;
		if (hierarchy.wide_arena)
		{
			stats.wide_memory = hierarchy.wide_memory;
			stats.wide_record_capacity = hierarchy.wide_record_capacity;
			stats.wide_nodes = hierarchy.wide_nodes;
			stats.wide_records = hierarchy.wide_nodes;
			stats.wide_leaves = hierarchy.wide_leaves;
		}
		stats.alternate_tlas_memory = hierarchy.memory;
		stats.alternate_roots = hierarchy.alternate_entry_count;
		stats.alternate_tlas_nodes = hierarchy.alternate_node_count;
	}
}
#endif

std::unique_ptr<D3D12RadeonRays> D3D12RadeonRays::create(IRenderDevice& render_device)
{
	auto* device = dynamic_cast<D3D12RenderDevice*>(&render_device);
	if (!device)
	{
		return nullptr;
	}

	std::array<wchar_t, 32768> filename{};
	const DWORD length = GetModuleFileNameW(nullptr, filename.data(), static_cast<DWORD>(filename.size()));
	if (length == 0 || length >= filename.size())
	{
		return nullptr;
	}
	const auto dll = std::filesystem::path(filename.data()).parent_path() / L"boreal-radeonrays.dll";
	auto impl = std::unique_ptr<Impl>(new Impl{ *device });
	impl->module = LoadLibraryExW(dll.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
	if (!impl->module)
	{
		return nullptr;
	}

	const auto bind = [module = impl->module]<typename Proc>(Proc& proc, const char* name)
	{
		const FARPROC address = GetProcAddress(module, name);
		static_assert(sizeof(proc) == sizeof(address));
		std::memcpy(&proc, &address, sizeof(proc));
		return proc != nullptr;
	};

	if (!bind(impl->create_context, "rrCreateContextDX") || !bind(impl->destroy_context, "rrDestroyContext") ||
		!bind(impl->wrap_buffer, "rrGetDevicePtrFromD3D12Resource") || !bind(impl->release_buffer, "rrReleaseDevicePtr") ||
		!bind(impl->wrap_list, "rrGetCommandStreamFromD3D12CommandList") || !bind(impl->release_list, "rrReleaseExternalCommandStream") ||
		!bind(impl->trace_sizes, "rrGetTraceMemoryRequirements") || !bind(impl->build_sizes, "rrGetGeometryBuildMemoryRequirements") ||
		!bind(impl->build, "rrCmdBuildGeometry") || !bind(impl->trace, "rrCmdIntersect"))
	{
		return nullptr;
	}
	const RRError error = impl->create_context(RR_API_VERSION, device->getD3D12Device(), device->getDirectCommandQueue(), &impl->context);
	if (error != RR_SUCCESS)
	{
		LOG_WARNING("Software GI", "Radeon Rays context creation failed ({})", static_cast<int>(error));
		return nullptr;
	}
	uint32_t (*scene_patch_version)() = nullptr;
	if (bind(scene_patch_version, "rrBorealScenePatchVersion") && scene_patch_version() == 1)
	{
		bind(impl->scene_build_sizes, "rrGetSceneBuildMemoryRequirements");
		bind(impl->build_scene, "rrCmdBuildScene");
	}
	return std::unique_ptr<D3D12RadeonRays>(new D3D12RadeonRays(std::move(impl)));
}


bool D3D12RadeonRays::getBuildSizes(IBuffer& vertices, IBuffer& indices, uint32_t vertex_count, uint32_t triangle_count,
	size_t& result, size_t& scratch) const
{
	Impl::Buffers buffers{ *impl_ };
	RRTriangleMeshPrimitive mesh{ buffers.wrap(vertices), vertex_count, 12, buffers.wrap(indices), triangle_count, RR_INDEX_TYPE_UINT32 };
	RRGeometryBuildInput geometry{ RR_PRIMITIVE_TYPE_TRIANGLE_MESH, 1, { &mesh } };
	RRBuildOptions options{};
	RRMemoryRequirements requirements{};
	if (!mesh.vertices || !mesh.triangle_indices ||
		impl_->build_sizes(impl_->context, &geometry, &options, &requirements) != RR_SUCCESS)
	{
		return false;
	}
	result = requirements.result_buffer_size;
	scratch = requirements.temporary_build_buffer_size;
	return result != 0 && scratch != 0;
}


bool D3D12RadeonRays::build(ICommandList& commands, IBuffer& vertices, IBuffer& indices, uint32_t vertex_count,
	uint32_t triangle_count, IBuffer& result, IBuffer& scratch, size_t result_offset)
{
	const uint64_t node_bytes = (uint64_t{ triangle_count } * 2 - 1) * kRadeonNodeStride;
	if (triangle_count == 0 || result_offset % kRadeonSceneAlignment != 0 ||
		result_offset > result.getDesc().size || node_bytes > result.getDesc().size - result_offset)
	{
		return false;
	}
	Impl::Buffers buffers{ *impl_ };
	RRTriangleMeshPrimitive mesh{ buffers.wrap(vertices), vertex_count, 12, buffers.wrap(indices), triangle_count, RR_INDEX_TYPE_UINT32 };
	RRGeometryBuildInput geometry{ RR_PRIMITIVE_TYPE_TRIANGLE_MESH, 1, { &mesh } };
	RRBuildOptions options{};
	const RRDevicePtr result_pointer = buffers.wrap(result, result_offset);
	const RRDevicePtr scratch_pointer = buffers.wrap(scratch);
	const RRCommandStream stream = impl_->wrap(commands);
	return mesh.vertices && mesh.triangle_indices && result_pointer && scratch_pointer && stream &&
		impl_->build(impl_->context, RR_BUILD_OPERATION_BUILD, &geometry, &options, scratch_pointer, result_pointer, stream) == RR_SUCCESS;
}

bool D3D12RadeonRays::copyGeometry(ICommandList& commands, IBuffer& source, size_t source_offset, IBuffer& destination,
	size_t destination_offset, size_t size)
{
	if (&source == &destination || source_offset > source.getDesc().size || destination_offset > destination.getDesc().size ||
		size > source.getDesc().size - source_offset || size > destination.getDesc().size - destination_offset)
	{
		return false;
	}
	auto& native = static_cast<D3D12CommandList&>(commands);
	native.getD3D12CommandList()->CopyBufferRegion(static_cast<D3D12Buffer&>(destination).getResource(), destination_offset,
		static_cast<D3D12Buffer&>(source).getResource(), source_offset, size);
	return true;
}

bool D3D12RadeonRays::buildWideBvh(ICommandList& commands, IBuffer& geometry, uint32_t triangle_count, uint32_t leaf_triangles)
{
	if (impl_->registered_scenes.contains(&geometry) || impl_->wide_scenes.contains(&geometry))
	{
		return false;
	}
	auto& native = static_cast<D3D12CommandList&>(commands);
	native.restoreDescriptorHeap();
	auto wide = D3D12WideBvh::create(impl_->device, native, geometry, triangle_count, leaf_triangles);
	if (!wide)
	{
		return false;
	}
	impl_->wide_scenes.emplace(&geometry, std::move(wide));
	return true;
}

bool D3D12RadeonRays::supportsInstancing() const
{
	return impl_->scene_build_sizes && impl_->build_scene;
}

bool D3D12RadeonRays::canBuildSharedScene(size_t instance_count, uint32_t max_triangles_per_blas, bool shared_wide)
{
	if (instance_count == 0 || instance_count > kMaxAlternateEntries || max_triangles_per_blas == 0)
	{
		return false;
	}
	// Direct wide references reserve two high bits for tags and stack sentinels.
	const uint32_t instance_bits = std::bit_width(static_cast<uint32_t>(instance_count) - 1);
	return !shared_wide || getWideNodeBits(max_triangles_per_blas) + instance_bits <= kSharedAddressBits;
}

bool D3D12RadeonRays::getSceneBuildSizes(uint32_t instance_count, size_t& result, size_t& scratch) const
{
	if (!supportsInstancing() || instance_count == 0)
	{
		return false;
	}
	RRSceneBuildInput input{ nullptr, instance_count };
	RRBuildOptions options{};
	RRMemoryRequirements requirements{};
	if (impl_->scene_build_sizes(impl_->context, &input, &options, &requirements) != RR_SUCCESS)
	{
		return false;
	}
	result = requirements.result_buffer_size;
	scratch = requirements.temporary_build_buffer_size;
	return result != 0 && scratch != 0;
}

bool D3D12RadeonRays::buildScene(ICommandList& commands, std::span<const RadeonRaysInstance> instances, IBuffer& result,
	IBuffer& scratch, IBuffer& hit_remap, IBuffer* primitive_remap, uint32_t first_world_instance, bool shared_wide)
{
	const bool shared_blas = first_world_instance != UINT32_MAX;
	if (!supportsInstancing() || instances.empty() || instances.size() > UINT32_MAX || (shared_wide && !shared_blas) ||
		impl_->registered_scenes.contains(&result) || impl_->wide_scenes.contains(&result))
	{
		return false;
	}
	if (hit_remap.getDesc().size < instances.size() * sizeof(RadeonRaysInstanceHitRemap) ||
		(primitive_remap && primitive_remap->getDesc().size / sizeof(uint32_t) > UINT32_MAX))
	{
		return false;
	}

	const uint32_t count = static_cast<uint32_t>(instances.size());
	SharedScenePlan plan;
	if (shared_blas)
	{
		const size_t min_size = getSceneTransformOffset(count) + size_t{ count } * 2 * kRadeonTransformStride;
		if (result.getDesc().size < min_size || !planSharedScene(instances, first_world_instance, shared_wide, plan))
		{
			LOG_WARNING("Radeon Rays", "Invalid shared BLAS layout or unsupported instance address range.");
			return false;
		}
		if ((shared_wide && !impl_->prepareWideBuildPipelines()) ||
			!impl_->prepareSharedTracePipelines(shared_wide, first_world_instance == 0, plan.shared_node_bits != 0))
		{
			return false;
		}
	}
	if (!impl_->prepareSceneRemap())
	{
		return false;
	}

	struct InstanceHandles
	{
		Impl& sdk;
		std::vector<RRInstance> values;
		~InstanceHandles()
		{
			for (const auto& instance : values)
			{
				if (instance.geometry)
				{
					sdk.release_buffer(sdk.context, instance.geometry);
				}
			}
		}
	} native_instances{ *impl_ };
	native_instances.values.reserve(instances.size());
	for (const auto& instance : instances)
	{
		const auto& m = instance.world;
		RRInstance& native = native_instances.values.emplace_back(RRInstance{ nullptr,
			{ { m.m00, m.m01, m.m02, m.m03 }, { m.m10, m.m11, m.m12, m.m13 }, { m.m20, m.m21, m.m22, m.m23 } } });
		if (!instance.geometry || (!shared_blas && instance.geometry_offset != 0) || impl_->wrap_buffer(impl_->context,
			static_cast<D3D12Buffer&>(*instance.geometry).getResource(), instance.geometry_offset, &native.geometry) != RR_SUCCESS)
		{
			return false;
		}
	}
	Impl::Buffers buffers{ *impl_ };
	const RRDevicePtr scratch_pointer = buffers.wrap(scratch);
	const RRCommandStream stream = impl_->wrap(commands);
	RRDevicePtr scene = nullptr;
	if (!scratch_pointer || !stream || impl_->wrap_buffer(impl_->context, static_cast<D3D12Buffer&>(result).getResource(), 0, &scene) != RR_SUCCESS)
	{
		return false;
	}
	// Keep even a partially recorded scene alive until releaseScene runs after its fence.
	auto& registered = impl_->registered_scenes.try_emplace(&result, *impl_, scene, hit_remap, primitive_remap, count).first->second;
	RRSceneBuildInput input{ native_instances.values.data(), count };
	RRBuildOptions options{};
	const RRError error = impl_->build_scene(impl_->context, &input, &options, scratch_pointer, scene, stream);
	auto& native_commands = static_cast<D3D12CommandList&>(commands);
	native_commands.restoreDescriptorHeap();
	if (error != RR_SUCCESS)
	{
		return false;
	}
	registered.first_world_instance = first_world_instance;
	registered.shared_blas = shared_blas;
	registered.shared_wide = shared_wide;
	registered.ready = !shared_blas || impl_->recordSharedScene(native_commands, *instances.front().geometry, registered, plan);
	return registered.ready;
}

bool D3D12RadeonRays::updateWideScene(ICommandList& commands, IBuffer& scene, std::span<const RadeonRaysInstance> local_instances,
	std::span<const RadeonRaysInstanceHitRemap> remap, const RadeonRaysSurfaceUpdates* surfaces)
{
	auto& native = static_cast<D3D12CommandList&>(commands);
	const auto entry = impl_->registered_scenes.find(&scene);
	if (native.getType() != ECommandListType::kDirect ||
		entry == impl_->registered_scenes.end() || !entry->second.ready || !entry->second.shared_wide ||
		local_instances.empty() || local_instances.size() != entry->second.first_world_instance || remap.size() != local_instances.size())
	{
		return false;
	}
	const bool update_surfaces = surfaces && !surfaces->draws.empty();
	if (update_surfaces && !impl_->prepareSurfaceUpdates(*surfaces, remap))
	{
		return false;
	}
	Impl::RegisteredScene& registered = entry->second;
	Impl::SharedHierarchy& hierarchy = *registered.hierarchy;
	std::vector<SharedBlasInstance> roots = hierarchy.wide_roots;
	const size_t roots_bytes = roots.size() * sizeof(SharedBlasInstance);
	const size_t transform_bytes = local_instances.size() * 2 * kRadeonTransformStride;
	const UploadAllocation upload = commands.allocateUpload(roots_bytes + transform_bytes + remap.size_bytes(), kRadeonSceneAlignment);
	if (!upload.isValid())
	{
		return false;
	}
	for (size_t i = 0; i < local_instances.size(); ++i)
	{
		const math::Matrix4x4& world = local_instances[i].world;
		const std::optional<math::Matrix4x4> inverse = invertAffineTransform(world);
		if (!inverse || remap[i].triangle_count != roots[i].padding[2])
		{
			return false;
		}
		// The SDK traversal layout stores an inverse/forward 3x4 matrix pair per instance.
		float transforms[2][3][4];
		for (uint32_t row = 0; row < 3; ++row)
		{
			for (uint32_t column = 0; column < 4; ++column)
			{
				transforms[0][row][column] = inverse->at(row, column);
				transforms[1][row][column] = world.at(row, column);
			}
		}
		std::memcpy(roots[i].world, transforms[1], kRadeonTransformStride);
		std::memcpy(upload.data + roots_bytes + i * sizeof(transforms), transforms, sizeof(transforms));
	}
	std::memcpy(upload.data, roots.data(), roots_bytes);
	std::memcpy(upload.data + roots_bytes + transform_bytes, remap.data(), remap.size_bytes());

	// Refit from staged instance headers. Only commit the new transforms and hit mapping after all allocations succeed.
	using State = EResourceState;
	commands.transitionBuffer(*hierarchy.nodes, State::kCommon, State::kUnorderedAccess);
	commands.transitionBuffer(*hierarchy.wide_geometries, State::kCommon, State::kShaderResource);
	const bool ready = impl_->refitWideRoots(native, hierarchy, registered.first_world_instance, getAddress(*upload.buffer) + upload.offset);
	commands.transitionBuffer(*hierarchy.nodes, State::kUnorderedAccess, State::kCommon);
	commands.transitionBuffer(*hierarchy.wide_geometries, State::kShaderResource, State::kCommon);
	if (!ready)
	{
		return false;
	}

	const auto copy = [&](IBuffer& buffer, size_t destination, size_t offset, size_t size)
	{
		commands.transitionBuffer(buffer, State::kCommon, State::kCopyDest);
		native.getD3D12CommandList()->CopyBufferRegion(static_cast<D3D12Buffer&>(buffer).getResource(), destination,
			static_cast<const D3D12Buffer&>(*upload.buffer).getResource(), upload.offset + offset, size);
		commands.transitionBuffer(buffer, State::kCopyDest, State::kCommon);
	};
	copy(*hierarchy.roots, 0, 0, roots_bytes);
	copy(scene, getSceneTransformOffset(registered.instance_count), roots_bytes, transform_bytes);
	copy(*registered.hit_remap, 0, roots_bytes + transform_bytes, remap.size_bytes());
	if (update_surfaces)
	{
		impl_->updateSurfaces(native, *surfaces, roots, remap);
	}
	hierarchy.wide_roots = std::move(roots);
	impl_->shadow_cache.batch = 0;
	return true;
}


void D3D12RadeonRays::releaseScene(IBuffer& result)
{
	impl_->wide_scenes.erase(&result);
	impl_->registered_scenes.erase(&result);
}

bool D3D12RadeonRays::trace(ICommandList& commands, IBuffer& geometry, IBuffer& rays, IBuffer& hits, uint32_t ray_count,
	bool closest_hit, [[maybe_unused]] ERayTraceStage stage, uint32_t second_ray_count, uint32_t first_ray,
	[[maybe_unused]] ERayTraceStage second_stage, [[maybe_unused]] IBuffer* csm_results)
{
	// SDK dispatches are ordered on the direct queue and finish with a UAV barrier.
	auto& native = static_cast<D3D12CommandList&>(commands);
	// Radeon Rays 4.1 dispatches 64 rays per group along the X dimension.
	constexpr uint32_t kMaxDispatchRays = 64 * D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION;
	const size_t ray_offset = size_t{first_ray} * rays.getDesc().stride;
	const size_t hit_offset = size_t{first_ray} * hits.getDesc().stride;
	if (native.getType() != ECommandListType::kDirect || ray_count == 0 || ray_count > kMaxDispatchRays ||
		second_ray_count >= ray_count ||
		ray_offset + size_t{ray_count} * rays.getDesc().stride > rays.getDesc().size ||
		hit_offset + size_t{ray_count} * hits.getDesc().stride > hits.getDesc().size || !impl_->reserveTraceScratch(ray_count))
	{
		return false;
	}
	IBuffer& scratch = *impl_->trace_scratch;
	const bool cache_requested = impl_->reuse_shadow_visibility && !closest_hit;
	const bool primary_trace = closest_hit && isPrimaryRayStage(stage) && (second_ray_count == 0 || isPrimaryRayStage(second_stage));
	const bool sort_requested = primary_trace && impl_->sorting_mode != ERaySortingMode::kDisabled;
	const bool sorted = sort_requested && impl_->reserveCompaction(ray_count) && impl_->reserveSorting();
	const bool compact = sorted || ((impl_->compaction_mode == ERayCompactionMode::kAll || cache_requested ||
		(impl_->compaction_mode == ERayCompactionMode::kPrimary && primary_trace) ||
		(impl_->compaction_mode == ERayCompactionMode::kAnyHit && !closest_hit)) && impl_->reserveCompaction(ray_count));
	const bool cached = compact && cache_requested && impl_->reserveShadowCache();
	Impl::Buffers buffers{ *impl_ };
	const auto scene = impl_->registered_scenes.find(&geometry);
	if (scene != impl_->registered_scenes.end() && !scene->second.ready)
	{
		return false;
	}
	const auto wide = impl_->wide_scenes.find(&geometry);
	IPipelineState* shared_pipeline = nullptr;
#ifndef BOREAL_DEPLOY
	bool sample_traversal = impl_->beginTraceCounters(native) && impl_->sample_traversal_enabled;
#else
	constexpr bool sample_traversal = false;
#endif
	if (scene != impl_->registered_scenes.end() && scene->second.shared_blas)
	{
		const bool world_only = scene->second.first_world_instance == 0;
		if (scene->second.shared_wide)
		{
			impl_->tryCompactWideArena(native, *scene->second.hierarchy);
		}
		const bool direct = scene->second.hierarchy->shared_node_bits != 0;
		shared_pipeline = scene->second.shared_wide ? impl_->prepareSharedWideTrace(closest_hit, compact, world_only, sample_traversal) :
			impl_->prepareSharedTrace(closest_hit, compact, world_only, sample_traversal, direct);
#ifndef BOREAL_DEPLOY
		if (!shared_pipeline && sample_traversal)
		{
			sample_traversal = false;
			shared_pipeline = scene->second.shared_wide ? impl_->prepareSharedWideTrace(closest_hit, compact, world_only, false) :
				impl_->prepareSharedTrace(closest_hit, compact, world_only, false, direct);
		}
#endif
		if (!shared_pipeline)
		{
			LOG_WARNING("Radeon Rays", "Engine traversal unavailable for suballocated BLAS.");
			return false;
		}
	}
	RRDevicePtr geometry_pointer = nullptr;
	RRDevicePtr ray_pointer = nullptr;
	RRDevicePtr hit_pointer = nullptr;
	RRDevicePtr scratch_pointer = nullptr;
	RRDevicePtr indirect_count = nullptr;
	RRCommandStream stream = nullptr;
	if (!shared_pipeline && wide == impl_->wide_scenes.end())
	{
		geometry_pointer = scene != impl_->registered_scenes.end() ? scene->second.handle : buffers.wrap(geometry);
		ray_pointer = compact ? buffers.wrap(*impl_->compaction.rays) : buffers.wrap(rays, ray_offset);
		hit_pointer = compact ? buffers.wrap(*impl_->compaction.hits) : buffers.wrap(hits, hit_offset);
		scratch_pointer = buffers.wrap(scratch);
		indirect_count = compact ? buffers.wrap(*impl_->compaction.count) : nullptr;
		stream = impl_->wrap(commands);
		if (!geometry_pointer || !ray_pointer || !hit_pointer || !scratch_pointer || !stream || (compact && !indirect_count))
		{
			return false;
		}
	}
	using State = EResourceState;
	if (sorted)
	{
		impl_->sortRays(native, rays, ray_count, ray_offset);
	}
	else if (compact)
	{
		impl_->compactRays(native, geometry, rays, ray_count, ray_offset, cached);
	}
	commands.transitionBuffer(scratch, State::kCommon, State::kUnorderedAccess);
	RRError result = RR_SUCCESS;
	{
		PROFILE_GPU(commands, "BVH traversal");
		if (wide != impl_->wide_scenes.end())
		{
			PROFILE_GPU(commands, wide->second->getName());
			wide->second->trace(native, compact ? *impl_->compaction.rays : rays, compact ? *impl_->compaction.hits : hits, scratch,
				compact ? impl_->compaction.count : nullptr, ray_count, compact ? 0 : ray_offset, compact ? 0 : hit_offset,
				closest_hit, impl_->prune_wide_pending);
		}
		else if (shared_pipeline)
		{
			const char* trace_name = scene->second.shared_wide ? "Shared Compressed BLAS" : "Shared BLAS BVH";
			PROFILE_GPU(commands, trace_name);
			IBuffer& trace_rays = compact ? *impl_->compaction.rays : rays;
			IBuffer& trace_hits = compact ? *impl_->compaction.hits : hits;
			if (scene->second.shared_wide)
			{
				impl_->dispatchSharedWideTrace(native, *shared_pipeline, scene->second, geometry, trace_rays, trace_hits, scratch,
					compact ? impl_->compaction.count : nullptr, ray_count, compact ? 0 : ray_offset, compact ? 0 : hit_offset, sample_traversal);
			}
			else
			{
				impl_->dispatchSharedTrace(native, *shared_pipeline, scene->second, geometry, trace_rays, trace_hits, scratch,
					compact ? impl_->compaction.count : nullptr, ray_count, compact ? 0 : ray_offset, compact ? 0 : hit_offset,
					sample_traversal);
			}
		}
		else
		{
			const RRIntersectQuery query = closest_hit ? RR_INTERSECT_QUERY_CLOSEST : RR_INTERSECT_QUERY_ANY;
			const RRIntersectQueryOutput output = closest_hit ? RR_INTERSECT_QUERY_OUTPUT_FULL_HIT : RR_INTERSECT_QUERY_OUTPUT_INSTANCE_ID;
			result = impl_->trace(impl_->context, geometry_pointer, query, ray_pointer, ray_count, indirect_count, output,
				hit_pointer, scratch_pointer, stream);
		}
	}
	// The SDK binds a native compute root signature, bypassing the RHI cache.
	if (scene != impl_->registered_scenes.end())
	{
		native.restoreDescriptorHeap();
	}
	else
	{
		native.invalidateComputeBindings();
	}
	commands.transitionBuffer(scratch, State::kUnorderedAccess, State::kCommon);
	if (compact)
	{
		impl_->scatterHits(native, rays, hits, ray_count, ray_offset, hit_offset, closest_hit, result == RR_SUCCESS, cached);
	}
	if (result == RR_SUCCESS && closest_hit && scene != impl_->registered_scenes.end())
	{
		impl_->remapSceneHits(native, scene->second, hits, ray_count, hit_offset);
	}
#ifndef BOREAL_DEPLOY
	if (result == RR_SUCCESS)
	{
		const uint32_t first_count = ray_count - second_ray_count;
		impl_->countRays(native, rays, hits, first_count, closest_hit, stage, first_ray, cached, 0, csm_results);
		impl_->countRays(native, rays, hits, second_ray_count, closest_hit, second_stage, first_ray + first_count, cached, first_count, nullptr);
	}
#endif
	return result == RR_SUCCESS;
}


void D3D12RadeonRays::setCompactionMode(ERayCompactionMode mode, bool reuse_shadow_visibility)
{
	impl_->compaction_mode = mode;
	impl_->reuse_shadow_visibility = reuse_shadow_visibility;
}


void D3D12RadeonRays::setSortingMode(ERaySortingMode mode)
{
	impl_->sorting_mode = mode;
}

void D3D12RadeonRays::setPruneWidePending(bool enabled)
{
	impl_->prune_wide_pending = enabled;
}


void D3D12RadeonRays::setSortingBounds(const math::AABB& bounds)
{
	impl_->sorting_bounds = bounds;
}

void D3D12RadeonRays::recordSubmission(uint64_t fence)
{
	impl_->shadow_cache.batch = 0;
#ifndef BOREAL_DEPLOY
	for (auto& entry : impl_->wide_scenes)
	{
		entry.second->recordSubmission(impl_->device, fence);
	}
#endif
	for (auto& entry : impl_->registered_scenes)
	{
		auto& hierarchy = entry.second.hierarchy;
		if (!entry.second.ready || !hierarchy)
		{
			continue;
		}
		if (hierarchy->wide_counts_readback && hierarchy->wide_counts_fence == 0)
		{
			hierarchy->wide_counts_fence = fence;
		}
		impl_->pollWideCounts(*hierarchy);
#ifndef BOREAL_DEPLOY
		if (!hierarchy->alternate_readback)
		{
			continue;
		}
		if (hierarchy->alternate_fence == 0)
		{
			hierarchy->alternate_fence = fence;
		}
		if (hierarchy->alternate_fence != 0 && impl_->device.isDirectQueueComplete(hierarchy->alternate_fence))
		{
			uint32_t counts[2]{};
			if (hierarchy->alternate_readback->read(counts, sizeof(counts)))
			{
				hierarchy->alternate_entry_count = counts[0];
				hierarchy->alternate_node_count = counts[1];
				impl_->device.getResourceManager().releaseBuffer(*hierarchy->alternate_readback);
				hierarchy->alternate_readback = nullptr;
			}
		}
#endif
	}
#ifndef BOREAL_DEPLOY
	if (impl_->active_stats)
	{
		impl_->active_stats->fence = fence;
		impl_->active_stats = nullptr;
	}
#endif
	if (fence != 0)
	{
		impl_->last_fence = fence;
		for (Impl::RetiredScratch& scratch : impl_->retired_scratch)
		{
			if (scratch.fence == 0)
			{
				scratch.fence = fence;
			}
		}
	}
	std::erase_if(impl_->retired_scratch, [this](const Impl::RetiredScratch& scratch)
	{
		if (scratch.fence == 0 || !impl_->device.isDirectQueueComplete(scratch.fence))
		{
			return false;
		}
		impl_->device.getResourceManager().releaseBuffer(*scratch.buffer);
		return true;
	});
	std::erase_if(impl_->streams, [this, fence](Impl::Stream& stream)
	{
		if (stream.fence == 0)
		{
			stream.fence = fence;
		}
		if (stream.fence == 0 || !impl_->device.isDirectQueueComplete(stream.fence))
		{
			return false;
		}
		impl_->release_list(impl_->context, stream.handle);
		return true;
	});
}


D3D12RadeonRays::~D3D12RadeonRays() = default;


D3D12RadeonRays::D3D12RadeonRays(std::unique_ptr<Impl> impl)
	: impl_(std::move(impl))
{
}

}  // namespace render
