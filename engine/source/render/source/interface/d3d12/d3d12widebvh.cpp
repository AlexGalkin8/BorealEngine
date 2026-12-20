#include "d3d12widebvh.hpp"

#include "d3d12buffer.hpp"
#include "d3d12commandlist.hpp"
#include "d3d12renderdevice.hpp"
#include "interface/gpuresourcemanager.h"
#include "pipelinestatemanager.hpp"

#include <engine/core/utility/log.h>
#include <engine/render/debug/gpuprofiler.h>

#include <algorithm>
#include <string>


namespace render {

namespace {

constexpr uint32_t kBinaryNodeStride = 64;
constexpr uint32_t kCompressedNodeStride = 64;
constexpr uint32_t kPackedTriangleStride = 40;
constexpr uint32_t kBuildGroupSize = 128;
constexpr uint32_t kCompressedTraceGroupSize = 128;
constexpr uint32_t kCompressedClosestRaysPerLane = 4;
constexpr uint32_t kMaxChildAddress = 0x7fffffffu >> 3;

D3D12_GPU_VIRTUAL_ADDRESS getAddress(IBuffer& buffer)
{
	return static_cast<D3D12Buffer&>(buffer).getResource()->GetGPUVirtualAddress();
}

size_t getTracePipelineIndex(bool closest_hit, bool indirect)
{
	return (closest_hit ? 0u : 1u) | (indirect ? 2u : 0u);
}

}  // namespace

D3D12WideBvh::D3D12WideBvh(GpuResourceManager& resources, IBuffer& binary)
	: resources_(resources)
	, binary_(binary)
{
}

D3D12WideBvh::~D3D12WideBvh()
{
	for (IBuffer* buffer : { children_, addresses_, counter_, triangles_ })
	{
		if (buffer)
		{
			resources_.releaseBuffer(*buffer);
		}
	}
#ifndef BOREAL_DEPLOY
	if (stats_readback_)
	{
		resources_.releaseBuffer(*stats_readback_);
	}
#endif
}

std::unique_ptr<D3D12WideBvh> D3D12WideBvh::create(D3D12RenderDevice& device, D3D12CommandList& commands,
	IBuffer& binary, uint32_t triangle_count, uint32_t leaf_triangles)
{
	const bool cluster_leaves = leaf_triangles != 1;
	if (triangle_count == 0 || (cluster_leaves && leaf_triangles != 2 && leaf_triangles != 4 && leaf_triangles != 8))
	{
		return nullptr;
	}
	const uint64_t binary_nodes = uint64_t{ triangle_count } * 2 - 1;
	const uint64_t max_children = binary_nodes - 1;
	if (max_children > kMaxChildAddress || binary_nodes * kBinaryNodeStride > binary.getDesc().size)
	{
		return nullptr;
	}
	auto& resources = device.getResourceManager();
	auto result = std::unique_ptr<D3D12WideBvh>(new D3D12WideBvh(resources, binary));
	auto& pipeline_state_manager = device.getPipelineStateManager();
	const wchar_t* leaf_define = leaf_triangles == 2 ? L"2" : leaf_triangles == 4 ? L"4" : L"8";
	ComputePipelineDesc build_desc{};
	build_desc.shader_state.shader_name = "gi/radeon_wide_build";
#ifndef BOREAL_DEPLOY
	build_desc.shader_state.addDefine(L"WIDE_BUILD_STATS", L"1");
#endif
	build_desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, 2);
	build_desc.resource_layout_state[1] = RootParameter::makeSRVDescriptor(0);
	for (uint32_t slot = 0; slot < 3; ++slot)
	{
		build_desc.resource_layout_state[slot + 2] = RootParameter::makeUAVDescriptor(slot);
	}
	if (cluster_leaves)
	{
		build_desc.shader_state.addDefine(L"WIDE_LEAF_CLUSTERS", leaf_define);
		build_desc.resource_layout_state[5] = RootParameter::makeUAVDescriptor(3);
	}
	IPipelineState* allocate_pipeline = pipeline_state_manager.createPipelineState(build_desc);
	build_desc.shader_state.addDefine(L"WIDE_EMIT", L"1");
	IPipelineState* emit_pipeline = pipeline_state_manager.createPipelineState(build_desc);
	if (!allocate_pipeline || !emit_pipeline)
	{
		return nullptr;
	}
	for (bool closest_hit : { true, false })
	{
		for (bool indirect : { false, true })
		{
			ComputePipelineDesc desc{};
			desc.shader_state.shader_name = "gi/radeon_wide_trace";
			if (closest_hit)
			{
				desc.shader_state.addDefine(L"WIDE_CLOSEST_RAYS_PER_LANE", std::to_wstring(kCompressedClosestRaysPerLane));
			}
			if (!closest_hit)
			{
				desc.shader_state.addDefine(L"RAY_TRACE_ANY", L"1");
			}
			if (indirect)
			{
				desc.shader_state.addDefine(L"RAY_TRACE_INDIRECT", L"1");
			}
			desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, 1);
			for (uint32_t slot = 0; slot < 3; ++slot)
			{
				desc.resource_layout_state[slot + 1] = RootParameter::makeSRVDescriptor(slot);
			}
			for (uint32_t slot = 0; slot < 4; ++slot)
			{
				desc.resource_layout_state[slot + 4] = RootParameter::makeUAVDescriptor(slot);
			}
			if (cluster_leaves)
			{
				desc.shader_state.addDefine(L"WIDE_LEAF_CLUSTERS", leaf_define);
				desc.resource_layout_state[8] = RootParameter::makeSRVDescriptor(3);
			}
			IPipelineState* pipeline = pipeline_state_manager.createPipelineState(desc);
			if (!pipeline)
			{
				return nullptr;
			}
			result->trace_pipelines_[getTracePipelineIndex(closest_hit, indirect)] = pipeline;
			if (closest_hit)
			{
				desc.shader_state.addDefine(L"WIDE_PRUNE_PENDING", L"1");
				result->prune_pipelines_[indirect ? 1 : 0] = pipeline_state_manager.createPipelineState(desc);
				if (!result->prune_pipelines_[indirect ? 1 : 0])
				{
					LOG_WARNING("Radeon Rays", "Deferred-node pruning shader unavailable. Using the original closest-hit traversal.");
				}
			}
		}
	}
	// Collapsing edges cannot increase their total count. For BVH4 the selected
	// internal nodes have even depth; each except the root has an odd-depth parent.
	// If E and O are their counts, E - 1 <= 2 * O and E + O = triangle_count - 1.
	// Thus even-depth nodes need at most floor((2 * internal_count + 1) / 3) records.
	constexpr auto usage = EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess;
	const uint32_t internal_count = triangle_count - 1;
	const uint64_t max_wide_nodes = (uint64_t{ internal_count } * 2 + 1) / 3;
	const uint32_t child_stride = kCompressedNodeStride;
	const uint64_t child_capacity = max_wide_nodes;
	const size_t child_bytes = static_cast<size_t>(std::max(uint64_t{ 1 }, child_capacity)) * child_stride;
	const size_t address_bytes = size_t{ std::max(1u, internal_count) } * sizeof(uint32_t);
	// Maximal leaf clusters and singleton leaves partition the source triangles.
	const size_t triangle_bytes = cluster_leaves ? size_t{ triangle_count } * kPackedTriangleStride : 0;
#ifdef BOREAL_DEPLOY
	const size_t counter_bytes = (cluster_leaves ? 2u : 1u) * sizeof(uint32_t);
#else
	const size_t counter_bytes = 3 * sizeof(uint32_t);
#endif
	result->children_ = resources.createBuffer({ child_bytes, 0, child_stride, usage });
	result->addresses_ = resources.createBuffer({ address_bytes, 0, sizeof(uint32_t), usage });
	result->counter_ = resources.createBuffer({ counter_bytes, 0, sizeof(uint32_t), usage });
	if (cluster_leaves)
	{
		result->triangles_ = resources.createBuffer({ triangle_bytes, 0, kPackedTriangleStride, usage });
	}
	if (!result->children_ || !result->addresses_ || !result->counter_ || (cluster_leaves && !result->triangles_))
	{
		return nullptr;
	}
	SET_RENDER_OBJECT_DEBUG_NAME(*result->children_, "RadeonCompressedWideNodes");
	SET_RENDER_OBJECT_DEBUG_NAME(*result->addresses_, "RadeonWideAddresses");
	SET_RENDER_OBJECT_DEBUG_NAME(*result->counter_, "RadeonWideChildCounter");
	if (result->triangles_)
	{
		SET_RENDER_OBJECT_DEBUG_NAME(*result->triangles_, "RadeonWideLeafTriangles");
	}
#ifndef BOREAL_DEPLOY
	for (const IBuffer* buffer : { result->children_, result->addresses_, result->counter_, result->triangles_ })
	{
		if (buffer)
		{
			const auto desc = static_cast<const D3D12Buffer&>(*buffer).getResource()->GetDesc();
			result->memory_.buffer_bytes += buffer->getDesc().size;
			result->memory_.allocated_bytes += device.getD3D12Device()->GetResourceAllocationInfo(0, 1, &desc).SizeInBytes;
		}
	}
	result->stats_readback_ = resources.createBuffer({ counter_bytes, 0, 0, EBufferUsage::kCpuRead });
	if (result->stats_readback_)
	{
		SET_RENDER_OBJECT_DEBUG_NAME(*result->stats_readback_, "RadeonWideBuildStats");
	}
#endif
	const uint32_t zero[3] = {};
	if (!commands.uploadBuffer(*result->counter_, zero, counter_bytes))
	{
		return nullptr;
	}
	using State = EResourceState;
	PROFILE_GPU(commands, "Build wide BVH");
	commands.transitionBuffer(binary, State::kUnorderedAccess, State::kShaderResource);
	commands.transitionBuffer(*result->addresses_, State::kCommon, State::kUnorderedAccess);
	commands.transitionBuffer(*result->children_, State::kCommon, State::kUnorderedAccess);
	commands.transitionBuffer(*result->counter_, State::kShaderResource, State::kUnorderedAccess);
	if (result->triangles_)
	{
		commands.transitionBuffer(*result->triangles_, State::kCommon, State::kUnorderedAccess);
	}
	auto* native = commands.getD3D12CommandList();
	const auto dispatch_nodes = [&](IPipelineState& pipeline, bool allocate)
	{
		commands.setPipelineState(pipeline);
		native->SetComputeRootShaderResourceView(1, getAddress(binary));
		native->SetComputeRootUnorderedAccessView(2, getAddress(*result->addresses_));
		native->SetComputeRootUnorderedAccessView(3, getAddress(*result->children_));
		native->SetComputeRootUnorderedAccessView(4, getAddress(*result->counter_));
		if (result->triangles_)
		{
			native->SetComputeRootUnorderedAccessView(5, getAddress(*result->triangles_));
		}
		constexpr uint32_t kMaxNodes = kBuildGroupSize * D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION;
		const uint32_t dispatch_count = std::max(1u, internal_count);
		for (uint32_t first = 0; first < dispatch_count;)
		{
			const uint32_t count = std::min(kMaxNodes, dispatch_count - first);
			const uint32_t constants[] = { internal_count, first };
			commands.setComputeRoot32BitConstants(0, 2, constants);
			commands.dispatch((count + kBuildGroupSize - 1) / kBuildGroupSize, 1, 1);
			first += count;
			if (allocate || cluster_leaves)
			{
				commands.bufferUavBarrier(*result->counter_);
			}
		}
	};
	dispatch_nodes(*allocate_pipeline, true);
	commands.bufferUavBarrier(*result->addresses_);
	dispatch_nodes(*emit_pipeline, false);
#ifndef BOREAL_DEPLOY
	if (result->stats_readback_)
	{
		commands.transitionBuffer(*result->counter_, State::kUnorderedAccess, State::kCopySrc);
		commands.copyBufferToReadback(*result->counter_, *result->stats_readback_, counter_bytes);
		commands.transitionBuffer(*result->counter_, State::kCopySrc, State::kCommon);
	}
	else
#endif
	{
		commands.transitionBuffer(*result->counter_, State::kUnorderedAccess, State::kCommon);
	}
	commands.transitionBuffer(*result->children_, State::kUnorderedAccess, State::kCommon);
	commands.transitionBuffer(*result->addresses_, State::kUnorderedAccess, State::kCommon);
	if (result->triangles_)
	{
		commands.transitionBuffer(*result->triangles_, State::kUnorderedAccess, State::kCommon);
	}
	commands.transitionBuffer(binary, State::kShaderResource, State::kUnorderedAccess);
	LOG_INFO("Radeon Rays", "{} allocated {} MiB ({} bytes) for nodes and addresses.", result->getName(),
		(child_bytes + address_bytes) / (1024 * 1024), child_bytes + address_bytes);
	if (cluster_leaves)
	{
		LOG_INFO("Radeon Rays", "Leaf clusters of up to {} triangles reserved {} MiB ({} bytes).", leaf_triangles,
			triangle_bytes / (1024 * 1024), triangle_bytes);
	}
	return result;
}

#ifndef BOREAL_DEPLOY
void D3D12WideBvh::recordSubmission(D3D12RenderDevice& device, uint64_t fence)
{
	if (!stats_readback_)
	{
		return;
	}
	if (stats_fence_ == 0)
	{
		stats_fence_ = fence;
	}
	if (stats_fence_ == 0 || !device.isDirectQueueComplete(stats_fence_))
	{
		return;
	}
	uint32_t counts[3]{};
	if (stats_readback_->read(counts, sizeof(counts)))
	{
		record_count_ = counts[0];
		node_count_ = counts[0];
		const uint32_t child_links = counts[2];
		// A rooted tree has one more node than child links, including a single-leaf tree.
		leaf_count_ = child_links + 1 - *node_count_;
		resources_.releaseBuffer(*stats_readback_);
		stats_readback_ = nullptr;
	}
}

void D3D12WideBvh::fillStats(BvhStats& stats) const
{
	stats.wide_memory = memory_;
	stats.wide_nodes = node_count_;
	stats.wide_leaves = leaf_count_;
	stats.wide_records = record_count_;
	stats.wide_record_capacity = children_->getDesc().size / children_->getDesc().stride;
}
#endif

void D3D12WideBvh::trace(D3D12CommandList& commands, IBuffer& rays, IBuffer& hits, IBuffer& scratch, IBuffer* active_count,
	uint32_t ray_count, size_t ray_offset, size_t hit_offset, bool closest_hit, bool prune_pending)
{
	using State = EResourceState;
	commands.transitionBuffer(binary_, State::kUnorderedAccess, State::kShaderResource);
	commands.transitionBuffer(*children_, State::kCommon, State::kShaderResource);
	commands.transitionBuffer(*addresses_, State::kCommon, State::kShaderResource);
	if (triangles_)
	{
		commands.transitionBuffer(*triangles_, State::kCommon, State::kShaderResource);
	}
	const bool indirect = active_count != nullptr;
	IPipelineState* pipeline = trace_pipelines_[getTracePipelineIndex(closest_hit, indirect)];
	const bool use_pruning = closest_hit && prune_pending && prune_pipelines_[indirect ? 1 : 0];
	if (use_pruning)
	{
		pipeline = prune_pipelines_[indirect ? 1 : 0];
	}
	commands.setPipelineState(*pipeline);
	auto* native = commands.getD3D12CommandList();
	commands.setComputeRoot32BitConstants(0, 1, &ray_count);
	native->SetComputeRootShaderResourceView(1, getAddress(binary_));
	native->SetComputeRootShaderResourceView(2, getAddress(*children_));
	native->SetComputeRootShaderResourceView(3, getAddress(*addresses_));
	native->SetComputeRootUnorderedAccessView(4, getAddress(active_count ? *active_count : scratch));
	native->SetComputeRootUnorderedAccessView(5, getAddress(rays) + ray_offset);
	native->SetComputeRootUnorderedAccessView(6, getAddress(hits) + hit_offset);
	native->SetComputeRootUnorderedAccessView(7, getAddress(scratch));
	if (triangles_)
	{
		native->SetComputeRootShaderResourceView(8, getAddress(*triangles_));
	}
	uint32_t rays_per_group = kCompressedTraceGroupSize;
	if (closest_hit && !use_pruning)
	{
		rays_per_group *= kCompressedClosestRaysPerLane;
	}
	commands.dispatch((ray_count + rays_per_group - 1) / rays_per_group, 1, 1);
	commands.bufferUavBarrier(hits);
	commands.bufferUavBarrier(scratch);
	commands.transitionBuffer(*addresses_, State::kShaderResource, State::kCommon);
	commands.transitionBuffer(*children_, State::kShaderResource, State::kCommon);
	if (triangles_)
	{
		commands.transitionBuffer(*triangles_, State::kShaderResource, State::kCommon);
	}
	commands.transitionBuffer(binary_, State::kShaderResource, State::kUnorderedAccess);
}

}  // namespace render
