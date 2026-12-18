#include "d3d12radeonrays.hpp"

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
using TraceGpuCounts = std::array<std::array<uint32_t, 4>, kRayStageCount>;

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

	struct PackedHierarchy
	{
		explicit PackedHierarchy(GpuResourceManager& manager) : resources(manager) {}
		PackedHierarchy(const PackedHierarchy&) = delete;
		PackedHierarchy& operator=(const PackedHierarchy&) = delete;

		GpuResourceManager& resources;
		IBuffer* nodes = nullptr;
		IBuffer* roots = nullptr;
		uint32_t top_node_count = 0;
		uint32_t root_node = 0;
		bool ready = false;

		~PackedHierarchy()
		{
			if (nodes)
			{
				resources.releaseBuffer(*nodes);
			}
			if (roots)
			{
				resources.releaseBuffer(*roots);
			}
		}
	};

	struct PackedInput
	{
		IBuffer* geometry;
		uint32_t triangle_count;
	};

	struct RegisteredScene
	{
		RRDevicePtr handle;
		IBuffer* hit_remap;
		IBuffer* primitive_remap;
		uint32_t instance_count;
		uint32_t first_world_instance = UINT32_MAX;
		Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> static_trace_heap;
		std::vector<PackedInput> packed_inputs;
		std::unique_ptr<PackedHierarchy> packed;
		bool packed_attempted = false;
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
		const auto address = [](IBuffer& buffer) { return static_cast<D3D12Buffer&>(buffer).getResource()->GetGPUVirtualAddress(); };
		{
			PROFILE_GPU(commands, "Ray bucket histogram");
			commands.setPipelineState(*sort_histogram_pipeline);
			native->SetComputeRootShaderResourceView(0, address(rays) + ray_offset);
			native->SetComputeRootUnorderedAccessView(1, address(*sort_buckets));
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
			native->SetComputeRootUnorderedAccessView(0, address(*sort_buckets));
			native->SetComputeRootUnorderedAccessView(1, address(*compaction.count));
			commands.setComputeRoot32BitConstants(2, kConstants, &constants);
			commands.dispatch(1, 1, 1);
			commands.bufferUavBarrier(*sort_buckets);
			commands.bufferUavBarrier(*compaction.count);
		}
		{
			PROFILE_GPU(commands, "Pack sorted primary rays");
			commands.setPipelineState(*sort_pack_pipeline);
			native->SetComputeRootShaderResourceView(0, address(rays) + ray_offset);
			native->SetComputeRootUnorderedAccessView(1, address(*sort_buckets));
			native->SetComputeRootUnorderedAccessView(2, address(*compaction.rays));
			native->SetComputeRootUnorderedAccessView(3, address(*compaction.indices));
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
		const auto address = [](IBuffer& buffer) { return static_cast<D3D12Buffer&>(buffer).getResource()->GetGPUVirtualAddress(); };
		native->SetComputeRootShaderResourceView(0, address(rays) + ray_offset);
		native->SetComputeRootUnorderedAccessView(1, address(*shadow_cache.owners));
		native->SetComputeRootUnorderedAccessView(2, address(*shadow_cache.keys));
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
		const auto address = [](IBuffer& buffer) { return static_cast<D3D12Buffer&>(buffer).getResource()->GetGPUVirtualAddress(); };
		native->SetComputeRootShaderResourceView(0, address(rays) + ray_offset);
		native->SetComputeRootUnorderedAccessView(1, address(*compaction.rays));
		native->SetComputeRootUnorderedAccessView(2, address(*compaction.indices));
		native->SetComputeRootUnorderedAccessView(3, address(*compaction.count));
		if (cached)
		{
			native->SetComputeRootShaderResourceView(5, address(*shadow_cache.owners));
			native->SetComputeRootShaderResourceView(6, address(*shadow_cache.keys));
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
			const auto address = [](IBuffer& buffer) { return static_cast<D3D12Buffer&>(buffer).getResource()->GetGPUVirtualAddress(); };
			native->SetComputeRootShaderResourceView(0, address(*compaction.indices));
			native->SetComputeRootShaderResourceView(1, address(*compaction.hits));
			native->SetComputeRootUnorderedAccessView(2, address(hits) + hit_offset);
			if (cached)
			{
				commands.transitionBuffer(rays, State::kUnorderedAccess, State::kShaderResource);
				native->SetComputeRootShaderResourceView(4, address(rays) + ray_offset);
				native->SetComputeRootShaderResourceView(5, address(*shadow_cache.owners));
				native->SetComputeRootShaderResourceView(6, address(*shadow_cache.keys));
				native->SetComputeRootUnorderedAccessView(7, address(*shadow_cache.visibility));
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

	Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> createStaticTraceHeap(std::span<const RadeonRaysInstance> instances)
	{
		D3D12_DESCRIPTOR_HEAP_DESC desc{};
		desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
		desc.NumDescriptors = static_cast<uint32_t>(instances.size());
		desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
		auto* native_device = device.getD3D12Device();
		Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> heap;
		if (FAILED(native_device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&heap))))
		{
			LOG_WARNING("Radeon Rays", "Could not allocate static traversal descriptors. Using SDK traversal.");
			return {};
		}
		SET_D3D12_RESOURCE_DEBUG_NAME(heap.Get(), "RadeonStaticSceneDescriptors");
		const uint32_t increment = native_device->GetDescriptorHandleIncrementSize(desc.Type);
		D3D12_CPU_DESCRIPTOR_HANDLE handle = heap->GetCPUDescriptorHandleForHeapStart();
		for (const RadeonRaysInstance& instance : instances)
		{
			auto* resource = static_cast<D3D12Buffer&>(*instance.geometry).getResource();
			D3D12_SHADER_RESOURCE_VIEW_DESC view{};
			view.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
			view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
			view.Buffer.StructureByteStride = static_cast<uint32_t>(kRadeonNodeStride);
			view.Buffer.NumElements = static_cast<uint32_t>(resource->GetDesc().Width / kRadeonNodeStride);
			native_device->CreateShaderResourceView(resource, &view, handle);
			handle.ptr += increment;
		}
		return heap;
	}

	bool preparePackedScene(D3D12CommandList& commands, RegisteredScene& scene, IBuffer& geometry)
	{
		if (scene.packed_attempted)
		{
			return scene.packed && scene.packed->ready;
		}
		scene.packed_attempted = true;
		if (scene.packed_inputs.empty())
		{
			return false;
		}
		if (!pack_pipeline_attempted)
		{
			pack_pipeline_attempted = true;
			ComputePipelineDesc desc{};
			desc.shader_state.shader_name = "gi/radeon_pack_nodes";
			desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, 5);
			desc.resource_layout_state[1] = RootParameter::makeSRVDescriptor(0);
			desc.resource_layout_state[2] = RootParameter::makeSRVDescriptor(1);
			desc.resource_layout_state[3] = RootParameter::makeUAVDescriptor(0);
			pack_bottom_pipeline = device.getPipelineStateManager().createPipelineState(desc);
			desc.shader_state.addDefine(L"PACK_TOP_LEVEL", L"1");
			pack_top_pipeline = device.getPipelineStateManager().createPipelineState(desc);
		}
		if (!pack_bottom_pipeline || !pack_top_pipeline)
		{
			return false;
		}
		struct CopyRange
		{
			IBuffer* source;
			uint32_t count;
			uint32_t base;
			uint32_t instance;
		};
		const uint64_t top_count = uint64_t{ scene.instance_count } * 2 - 1;
		uint64_t node_count = top_count;
		std::vector<uint32_t> roots(scene.instance_count);
		std::vector<CopyRange> ranges;
		std::unordered_map<IBuffer*, uint32_t> local_roots;
		for (uint32_t i = 0; i < scene.instance_count; ++i)
		{
			const PackedInput& input = scene.packed_inputs[i];
			if (i < scene.first_world_instance)
			{
				const auto existing = local_roots.find(input.geometry);
				if (existing != local_roots.end())
				{
					roots[i] = existing->second;
					continue;
				}
			}
			const uint64_t count = uint64_t{ input.triangle_count } * 2 - 1;
			if (input.triangle_count == 0 || count > input.geometry->getDesc().size / kRadeonNodeStride ||
				node_count + count >= UINT32_MAX - 1)
			{
				return false;
			}
			roots[i] = static_cast<uint32_t>(node_count);
			if (i < scene.first_world_instance)
			{
				local_roots.emplace(input.geometry, roots[i]);
			}
			ranges.push_back({ input.geometry, static_cast<uint32_t>(count), roots[i], i });
			node_count += count;
		}
		auto& resources = device.getResourceManager();
		auto packed = std::make_unique<PackedHierarchy>(resources);
		packed->nodes = resources.createBuffer({ size_t{node_count} * kRadeonNodeStride, 0, static_cast<uint32_t>(kRadeonNodeStride),
			EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess });
		packed->roots = resources.createBuffer({ roots.size() * sizeof(uint32_t), 0, sizeof(uint32_t), EBufferUsage::kStructured });
		if (!packed->nodes || !packed->roots)
		{
			LOG_WARNING("Radeon Rays", "Could not allocate packed scene nodes. Using static traversal.");
			return false;
		}
		SET_RENDER_OBJECT_DEBUG_NAME(*packed->nodes, "RadeonPackedSceneNodes");
		SET_RENDER_OBJECT_DEBUG_NAME(*packed->roots, "RadeonPackedInstanceRoots");
		packed->top_node_count = static_cast<uint32_t>(top_count);
		packed->root_node = scene.instance_count == 1 && scene.first_world_instance == 0 ? roots[0] : 0;
		scene.packed = std::move(packed);
		auto& hierarchy = *scene.packed;
		PROFILE_GPU(commands, "Pack BVH nodes");
		if (!commands.uploadBuffer(*hierarchy.roots, roots.data(), roots.size() * sizeof(uint32_t)))
		{
			return false;
		}
		using State = EResourceState;
		commands.transitionBuffer(*hierarchy.nodes, State::kCommon, State::kUnorderedAccess);
		commands.transitionBuffer(geometry, State::kUnorderedAccess, State::kShaderResource);
		const auto address = [](IBuffer& buffer) { return static_cast<D3D12Buffer&>(buffer).getResource()->GetGPUVirtualAddress(); };
		auto* native = commands.getD3D12CommandList();
		const auto pack = [&](IPipelineState& pipeline, const CopyRange& range)
		{
			commands.setPipelineState(pipeline);
			native->SetComputeRootShaderResourceView(1, address(*range.source));
			native->SetComputeRootShaderResourceView(2, address(*hierarchy.roots));
			native->SetComputeRootUnorderedAccessView(3, address(*hierarchy.nodes));
			constexpr uint32_t kMaxNodes = 128 * D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION;
			for (uint32_t first = 0; first < range.count;)
			{
				const uint32_t count = std::min(kMaxNodes, range.count - first);
				const uint32_t constants[] = { range.count, range.base, scene.first_world_instance, range.instance, first };
				commands.setComputeRoot32BitConstants(0, 5, constants);
				commands.dispatch((count + 127) / 128, 1, 1);
				first += count;
			}
		};
		pack(*pack_top_pipeline, { &geometry, hierarchy.top_node_count, 0, 0 });
		for (const CopyRange& range : ranges)
		{
			pack(*pack_bottom_pipeline, range);
		}
		commands.transitionBuffer(geometry, State::kShaderResource, State::kUnorderedAccess);
		commands.transitionBuffer(*hierarchy.nodes, State::kUnorderedAccess, State::kCommon);
		commands.transitionBuffer(*hierarchy.roots, State::kShaderResource, State::kCommon);
		hierarchy.ready = true;
		LOG_INFO("Radeon Rays", "Packed {} BVH nodes ({} MiB) into one buffer.", node_count, node_count * kRadeonNodeStride / (1024 * 1024));
		return true;
	}

	IPipelineState* prepareStaticTrace(bool closest_hit, bool indirect, bool world_only, bool packed)
	{
		const size_t index = (closest_hit ? 0u : 1u) | (indirect ? 2u : 0u) | (world_only ? 4u : 0u) | (packed ? 8u : 0u);
		if (!static_trace_attempted[index])
		{
			static_trace_attempted[index] = true;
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
			if (packed)
			{
				desc.shader_state.addDefine(L"RAY_TRACE_PACKED", L"1");
			}
			desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, packed ? 4 : 2);
			for (uint32_t slot = 0; slot < 6; ++slot)
			{
				desc.resource_layout_state[slot + 1] = RootParameter::makeUAVDescriptor(slot);
			}
			if (packed)
			{
				desc.resource_layout_state[1] = RootParameter::makeSRVDescriptor(0);
				desc.resource_layout_state[7] = RootParameter::makeSRVDescriptor(1);
			}
			else
			{
				desc.resource_layout_state[7] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, UINT32_MAX } });
			}
			static_trace_pipelines[index] = device.getPipelineStateManager().createPipelineState(desc);
			if (!static_trace_pipelines[index])
			{
				LOG_WARNING("Radeon Rays", "Could not compile static traversal variant. Using SDK traversal.");
			}
		}
		return static_trace_pipelines[index];
	}

	void dispatchStaticTrace(D3D12CommandList& commands, IPipelineState& pipeline, const RegisteredScene& scene, IBuffer& geometry,
		IBuffer& rays, IBuffer& hits, IBuffer& scratch, IBuffer* active_count, uint32_t count, size_t ray_offset, size_t hit_offset, bool packed)
	{
		using State = EResourceState;
		commands.setPipelineState(pipeline);
		auto* native = commands.getD3D12CommandList();
		const auto address = [](IBuffer& buffer) { return static_cast<D3D12Buffer&>(buffer).getResource()->GetGPUVirtualAddress(); };
		const auto geometry_address = address(geometry);
		if (packed)
		{
			const PackedHierarchy& hierarchy = *scene.packed;
			commands.transitionBuffer(*hierarchy.nodes, State::kCommon, State::kShaderResource);
			commands.transitionBuffer(*hierarchy.roots, State::kCommon, State::kShaderResource);
			const uint32_t constants[] = { count, scene.first_world_instance, hierarchy.top_node_count, hierarchy.root_node };
			commands.setComputeRoot32BitConstants(0, 4, constants);
			native->SetComputeRootShaderResourceView(1, address(*hierarchy.nodes));
			native->SetComputeRootShaderResourceView(7, address(*hierarchy.roots));
		}
		else
		{
			ID3D12DescriptorHeap* heap = scene.static_trace_heap.Get();
			native->SetDescriptorHeaps(1, &heap);
			const uint32_t constants[] = { count, scene.first_world_instance };
			commands.setComputeRoot32BitConstants(0, 2, constants);
			native->SetComputeRootUnorderedAccessView(1, geometry_address);
			native->SetComputeRootDescriptorTable(7, heap->GetGPUDescriptorHandleForHeapStart());
		}
		native->SetComputeRootUnorderedAccessView(2, geometry_address + getSceneTransformOffset(scene.instance_count));
		native->SetComputeRootUnorderedAccessView(3, address(active_count ? *active_count : scratch));
		native->SetComputeRootUnorderedAccessView(4, address(rays) + ray_offset);
		native->SetComputeRootUnorderedAccessView(5, address(hits) + hit_offset);
		native->SetComputeRootUnorderedAccessView(6, address(scratch));
		commands.dispatch((count + kRadeonSceneTraceGroupSize - 1) / kRadeonSceneTraceGroupSize, 1, 1);
		if (packed)
		{
			commands.transitionBuffer(*scene.packed->nodes, State::kShaderResource, State::kCommon);
			commands.transitionBuffer(*scene.packed->roots, State::kShaderResource, State::kCommon);
		}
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
		const auto address = [](IBuffer& buffer) { return static_cast<D3D12Buffer&>(buffer).getResource()->GetGPUVirtualAddress(); };
		native->SetComputeRootShaderResourceView(0, address(*scene.hit_remap));
		native->SetComputeRootUnorderedAccessView(1, address(hits) + offset);
		native->SetComputeRootShaderResourceView(3, address(scene.primitive_remap ? *scene.primitive_remap : *scene.hit_remap));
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
		for (const auto& [buffer, scene] : registered_scenes)
		{
			release_buffer(context, scene.handle);
		}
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
	bool static_fast_path = true;
	bool packed_bvh = false;
	bool prune_wide_pending = false;
	std::array<IPipelineState*, 16> static_trace_pipelines{};
	std::array<bool, 16> static_trace_attempted{};
	bool pack_pipeline_attempted = false;
	IPipelineState* pack_top_pipeline = nullptr;
	IPipelineState* pack_bottom_pipeline = nullptr;

#ifndef BOREAL_DEPLOY
	struct StatsReadback
	{
		IBuffer* buffer = nullptr;
		FenceValue fence = 0;
		RayTraceStats stats;
	};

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
				latest_stats = readback.stats;
			}
		}
		readback.fence = 0;
	}
}


void D3D12RadeonRays::beginStats(bool enabled, uint64_t frame)
{
	auto& stats = *impl_;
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
	const auto address = [](IBuffer& buffer) { return static_cast<D3D12Buffer&>(buffer).getResource()->GetGPUVirtualAddress(); };
	native->SetComputeRootShaderResourceView(0, address(rays) + uint64_t{first_ray} * rays.getDesc().stride);
	native->SetComputeRootShaderResourceView(1, address(hits) + uint64_t{first_ray} * hits.getDesc().stride);
	native->SetComputeRootShaderResourceView(2, cached ? address(*compaction.indices) + uint64_t{compact_offset} * sizeof(uint32_t) : address(rays));
	native->SetComputeRootUnorderedAccessView(3, address(*stats_buffer));
	native->SetComputeRootShaderResourceView(5, address(csm_results ? *csm_results : rays));

	if (!stats_written)
	{
		commands.transitionBuffer(*stats_buffer, State::kCommon, State::kUnorderedAccess);
		const uint32_t reset[] = { 0, kRayStageCount, 0, 0, 0 };
		commands.setComputeRoot32BitConstants(4, 5, reset);
		commands.dispatch(1, 1, 1);
		stats_written = true;
	}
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
	uint32_t triangle_count, IBuffer& result, IBuffer& scratch)
{
	Impl::Buffers buffers{ *impl_ };
	RRTriangleMeshPrimitive mesh{ buffers.wrap(vertices), vertex_count, 12, buffers.wrap(indices), triangle_count, RR_INDEX_TYPE_UINT32 };
	RRGeometryBuildInput geometry{ RR_PRIMITIVE_TYPE_TRIANGLE_MESH, 1, { &mesh } };
	RRBuildOptions options{};
	const RRDevicePtr result_pointer = buffers.wrap(result);
	const RRDevicePtr scratch_pointer = buffers.wrap(scratch);
	const RRCommandStream stream = impl_->wrap(commands);
	return mesh.vertices && mesh.triangle_indices && result_pointer && scratch_pointer && stream &&
		impl_->build(impl_->context, RR_BUILD_OPERATION_BUILD, &geometry, &options, scratch_pointer, result_pointer, stream) == RR_SUCCESS;
}

bool D3D12RadeonRays::buildWideBvh(ICommandList& commands, IBuffer& geometry, uint32_t triangle_count, uint32_t width, bool compressed)
{
	if (impl_->registered_scenes.contains(&geometry) || impl_->wide_scenes.contains(&geometry))
	{
		return false;
	}
	auto& native = static_cast<D3D12CommandList&>(commands);
	native.restoreDescriptorHeap();
	auto wide = D3D12WideBvh::create(impl_->device, native, geometry, triangle_count, width, compressed);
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
	IBuffer& scratch, IBuffer& hit_remap, IBuffer* primitive_remap, uint32_t first_world_instance)
{
	if (!supportsInstancing() || instances.empty() || instances.size() > UINT32_MAX ||
		hit_remap.getDesc().size < instances.size() * sizeof(RadeonRaysInstanceHitRemap) ||
		(primitive_remap && primitive_remap->getDesc().size / sizeof(uint32_t) > UINT32_MAX) ||
		impl_->registered_scenes.contains(&result) || !impl_->prepareSceneRemap())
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
		if (!instance.geometry || impl_->wrap_buffer(impl_->context,
			static_cast<D3D12Buffer&>(*instance.geometry).getResource(), 0, &native.geometry) != RR_SUCCESS)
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
	const auto count = static_cast<uint32_t>(instances.size());
	auto& registered = impl_->registered_scenes.emplace(&result, Impl::RegisteredScene{ scene, &hit_remap, primitive_remap, count })
		.first->second;
	RRSceneBuildInput input{ native_instances.values.data(), count };
	RRBuildOptions options{};
	const RRError error = impl_->build_scene(impl_->context, &input, &options, scratch_pointer, scene, stream);
	static_cast<D3D12CommandList&>(commands).restoreDescriptorHeap();
	if (error == RR_SUCCESS && first_world_instance < count)
	{
		const bool identity_range = std::ranges::all_of(instances.subspan(first_world_instance), [](const RadeonRaysInstance& instance)
		{
			return instance.world == math::Matrix4x4::identity();
		});
		const size_t min_size = getSceneTransformOffset(count) + size_t{ count } * 2 * kRadeonTransformStride;
		if (identity_range && result.getDesc().size >= min_size)
		{
			registered.static_trace_heap = impl_->createStaticTraceHeap(instances);
			registered.first_world_instance = first_world_instance;
			registered.packed_inputs.reserve(instances.size());
			for (const RadeonRaysInstance& instance : instances)
			{
				registered.packed_inputs.push_back({ instance.geometry, instance.triangle_count });
			}
		}
		else
		{
			LOG_WARNING("Radeon Rays", "Static traversal requires identity world-space instances and a valid TLAS layout. Using SDK traversal.");
		}
	}
	return error == RR_SUCCESS;
}

void D3D12RadeonRays::releaseScene(IBuffer& result)
{
	impl_->wide_scenes.erase(&result);
	const auto scene = impl_->registered_scenes.find(&result);
	if (scene != impl_->registered_scenes.end())
	{
		impl_->release_buffer(impl_->context, scene->second.handle);
		impl_->registered_scenes.erase(scene);
	}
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
	const auto wide = impl_->wide_scenes.find(&geometry);
	IPipelineState* static_pipeline = nullptr;
	bool packed = false;
	if (impl_->static_fast_path && scene != impl_->registered_scenes.end() && scene->second.static_trace_heap)
	{
		const bool world_only = scene->second.first_world_instance == 0;
		if (impl_->packed_bvh && impl_->preparePackedScene(native, scene->second, geometry))
		{
			static_pipeline = impl_->prepareStaticTrace(closest_hit, compact, world_only, true);
			packed = static_pipeline != nullptr;
		}
		if (!static_pipeline)
		{
			static_pipeline = impl_->prepareStaticTrace(closest_hit, compact, world_only, false);
		}
	}
	RRDevicePtr geometry_pointer = nullptr;
	RRDevicePtr ray_pointer = nullptr;
	RRDevicePtr hit_pointer = nullptr;
	RRDevicePtr scratch_pointer = nullptr;
	RRDevicePtr indirect_count = nullptr;
	RRCommandStream stream = nullptr;
	if (!static_pipeline && wide == impl_->wide_scenes.end())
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
		else if (static_pipeline)
		{
			PROFILE_GPU(commands, packed ? "Packed BVH" : "Static Fast Path");
			IBuffer& trace_rays = compact ? *impl_->compaction.rays : rays;
			IBuffer& trace_hits = compact ? *impl_->compaction.hits : hits;
			impl_->dispatchStaticTrace(native, *static_pipeline, scene->second, geometry, trace_rays, trace_hits, scratch,
				compact ? impl_->compaction.count : nullptr, ray_count, compact ? 0 : ray_offset, compact ? 0 : hit_offset, packed);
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

void D3D12RadeonRays::setStaticFastPath(bool enabled)
{
	impl_->static_fast_path = enabled;
}

void D3D12RadeonRays::setPackedBvh(bool enabled)
{
	impl_->packed_bvh = enabled;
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
