#include "radeonraysblas.hpp"

#include "d3d12buffer.hpp"
#include "d3d12commandlist.hpp"
#include <engine/render/interface/raytracing.h>
#include "d3d12renderdevice.hpp"
#include "d3d12widebvh.hpp"
#include "pipelinestatemanager.hpp"
#include "radeonrayscontext.hpp"
#include "radeonraysstats.hpp"

#include <engine/core/utility/log.h>
#include <engine/render/debug/gpuprofiler.h>

#include <algorithm>
#include <array>
#include <bit>
#include <unordered_map>
#include <utility>


namespace render {

namespace {

constexpr uint32_t kSharedWideNodeStride = 48;
constexpr uint32_t kSharedWideTriangleStride = 40;
constexpr uint32_t kSharedWideCountBits = 3;
// SahWidePlan: four costs or layout words, four node counts, splits and arrivals or triangle count.
constexpr uint32_t kSharedWideSahPlanStride = 40;
constexpr uint32_t kSharedWideCounterCount = 7;
constexpr uint32_t kSahPlanReady = 1;
constexpr uint32_t kSahPlanCapacityFallback = 2;
constexpr uint32_t kSahPlanIncomplete = 3;

constexpr uint32_t kSharedAddressBits = 30;

uint32_t getWideNodeBits(uint32_t max_triangles)
{
	return std::bit_width(max_triangles - 1) + kSharedWideCountBits;
}

bool planWideGeometry(const RayTracingInstance& input, std::unordered_map<size_t, uint32_t>& geometry_indices,
	RadeonRaysBLAS::Plan& plan, SharedBlasInstance& root)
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
	root.geometry_index = entry->second;
	root.node_offset = geometry.node_offset;
	root.triangle_offset = geometry.triangle_offset;
	root.triangle_count = geometry.triangle_count;
	return true;
}

}  // namespace


#ifndef BOREAL_DEPLOY
RadeonRaysBLAS::RadeonRaysBLAS(D3D12RenderDevice& device, RadeonRaysContext& sdk, RadeonRaysResources& buffers,
	RadeonRaysStats& counters)
	: device_(device)
	, sdk_(sdk)
	, buffers_(buffers)
	, counters_(counters)
{
}


void RadeonRaysBLAS::Shared::fillStats(BvhStats& stats) const
{
	stats.wide_memory = memory;
	stats.wide_record_capacity = record_capacity;
	stats.wide_nodes = nodes;
	stats.wide_records = nodes;
	stats.wide_leaves = leaves;
}
#else
RadeonRaysBLAS::RadeonRaysBLAS(D3D12RenderDevice& device, RadeonRaysContext& sdk, RadeonRaysResources& buffers)
	: device_(device)
	, sdk_(sdk)
	, buffers_(buffers)
{
}
#endif


bool RadeonRaysBLAS::getBuildSizes(IBuffer& vertices, IBuffer& indices, uint32_t vertex_count, uint32_t triangle_count,
	size_t& result, size_t& scratch) const
{
	return sdk_.getBuildSizes(vertices, indices, vertex_count, triangle_count, result, scratch);
}


bool RadeonRaysBLAS::build(ICommandList& commands, IBuffer& vertices, IBuffer& indices, uint32_t vertex_count,
	uint32_t triangle_count, IBuffer& result, IBuffer& scratch, size_t result_offset)
{
	const uint64_t node_bytes = (uint64_t{ triangle_count } * 2 - 1) * kNodeStride;
	if (triangle_count == 0 || result_offset % kAlignment != 0 ||
		result_offset > result.getDesc().size || node_bytes > result.getDesc().size - result_offset)
	{
		return false;
	}
	return sdk_.build(commands, vertices, indices, vertex_count, triangle_count, result, scratch, result_offset);
}

bool RadeonRaysBLAS::copyGeometry(ICommandList& commands, IBuffer& source, size_t source_offset, IBuffer& destination,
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


std::unique_ptr<D3D12WideBvh> RadeonRaysBLAS::buildWide(ICommandList& commands, IBuffer& geometry,
	uint32_t triangles, uint32_t leaf_triangles)
{
	auto& native = static_cast<D3D12CommandList&>(commands);
	native.restoreDescriptorHeap();
	return D3D12WideBvh::create(device_, native, geometry, triangles, leaf_triangles);
}


bool RadeonRaysBLAS::canBuildShared(size_t instance_count, uint32_t max_triangles_per_blas)
{
	if (instance_count == 0 || instance_count > kMaxEntries || max_triangles_per_blas == 0)
	{
		return false;
	}
	// Direct wide references reserve two high bits for tags and stack sentinels.
	const uint32_t instance_bits = std::bit_width(static_cast<uint32_t>(instance_count) - 1);
	return getWideNodeBits(max_triangles_per_blas) + instance_bits <= kSharedAddressBits;
}


bool RadeonRaysBLAS::planShared(std::span<const RayTracingInstance> instances, uint32_t first_world_instance, Plan& plan)
{
	if (instances.empty())
	{
		return false;
	}
	const IBuffer* arena = instances.front().geometry;
	if (!arena || first_world_instance > instances.size() || instances.size() > kMaxEntries)
	{
		return false;
	}
	const uint32_t instance_count = static_cast<uint32_t>(instances.size());
	plan.roots.reserve(instance_count);
	std::unordered_map<size_t, uint32_t> geometry_indices;
	for (const RayTracingInstance& input : instances)
	{
		const uint64_t node_count = uint64_t{ input.triangle_count } * 2 - 1;
		if (input.geometry != arena || input.triangle_count == 0 || input.geometry_offset % kNodeStride != 0 ||
			input.geometry_offset > arena->getDesc().size || node_count * kNodeStride > arena->getDesc().size - input.geometry_offset ||
			input.geometry_offset / kNodeStride > UINT32_MAX)
		{
			return false;
		}
		const math::Matrix4x4& m = input.world;
		if (plan.roots.size() >= first_world_instance && m != math::Matrix4x4::identity())
		{
			return false;
		}
		plan.max_triangles = std::max(plan.max_triangles, input.triangle_count);
		SharedBlasInstance root{ 0, 0, 0, 0,
			{ { m.m00, m.m01, m.m02, m.m03 }, { m.m10, m.m11, m.m12, m.m13 }, { m.m20, m.m21, m.m22, m.m23 } } };
		if (!planWideGeometry(input, geometry_indices, plan, root))
		{
			return false;
		}
		plan.roots.push_back(root);
	}
	if (!canBuildShared(instance_count, plan.max_triangles))
	{
		return false;
	}
	plan.shared_node_bits = getWideNodeBits(plan.max_triangles);
	return true;
}


bool RadeonRaysBLAS::allocateWideScratch(uint32_t max_triangles, WideBuildScratch& scratch)
{
	constexpr auto usage = EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess;
	scratch.addresses = buffers_.allocateTemporary({ (size_t{ max_triangles } * 2 - 1) * sizeof(uint32_t),
		0, sizeof(uint32_t), usage }, "RadeonSharedWideBuildAddresses");
	scratch.counter = buffers_.allocateTemporary({ kSharedWideCounterCount * sizeof(uint32_t), 0, sizeof(uint32_t), usage },
		"RadeonSharedWideBuildCounter");
	scratch.sah_plans = buffers_.allocateTemporary({ size_t{ std::max(1u, max_triangles - 1) } * kSharedWideSahPlanStride,
		0, kSharedWideSahPlanStride, usage }, "RadeonSharedWideSahPlans");
	return scratch.addresses && scratch.counter && scratch.sah_plans;
}


bool RadeonRaysBLAS::prepareShared()
{
	if (!treelet_init_pipeline_ || !treelet_pipeline_)
	{
		ComputePipelineDesc desc{};
		desc.shader_state.shader_name = "raytracing/bvh/radeon_treelet_optimize";
		desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, 2);
		for (uint32_t slot = 0; slot < 3; ++slot)
		{
			desc.resource_layout_state[slot + 1] = RootParameter::makeUAVDescriptor(slot);
		}
		auto init_desc = desc;
		init_desc.shader_state.addDefine(L"TREELET_INIT", L"1");
#ifndef BOREAL_DEPLOY
		desc.shader_state.addDefine(L"TREELET_BUILD_STATS", L"1");
#endif
		treelet_pipeline_ = device_.getPipelineStateManager().createPipelineState(desc);
		treelet_init_pipeline_ = device_.getPipelineStateManager().createPipelineState(init_desc);
	}
	if (!treelet_init_pipeline_ || !treelet_pipeline_)
	{
		return false;
	}
	const auto ready = [this]()
	{
		return allocate_pipeline_ && emit_pipeline_ &&
			sah_init_pipeline_ && sah_plan_pipeline_ && depth_first_links_pipeline_;
	};
	if (!ready())
	{
		ComputePipelineDesc desc{};
		desc.shader_state.shader_name = "raytracing/bvh/radeon_wide_build";
		desc.shader_state.addDefine(L"WIDE_LEAF_CLUSTERS", L"2");
		desc.shader_state.addDefine(L"WIDE_SHARED_BUILD", L"1");
		desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, 3);
		desc.resource_layout_state[1] = RootParameter::makeSRVDescriptor(0);
		for (uint32_t slot = 0; slot < 5; ++slot)
		{
			desc.resource_layout_state[slot + 2] = RootParameter::makeUAVDescriptor(slot);
		}
		desc.resource_layout_state[7] = RootParameter::makeUAVDescriptor(5);
		ComputePipelineDesc links_desc = desc;
		links_desc.shader_state.addDefine(L"WIDE_DEPTH_FIRST_LINKS", L"1");
		depth_first_links_pipeline_ = device_.getPipelineStateManager().createPipelineState(links_desc);
		ComputePipelineDesc init_desc = desc;
		init_desc.shader_state.addDefine(L"WIDE_SAH_INIT", L"1");
		sah_init_pipeline_ = device_.getPipelineStateManager().createPipelineState(init_desc);
		ComputePipelineDesc plan_desc = desc;
		plan_desc.shader_state.addDefine(L"WIDE_SAH_PLAN", L"1");
		sah_plan_pipeline_ = device_.getPipelineStateManager().createPipelineState(plan_desc);
#ifndef BOREAL_DEPLOY
		desc.shader_state.addDefine(L"WIDE_BUILD_STATS", L"1");
#endif
		allocate_pipeline_ = device_.getPipelineStateManager().createPipelineState(desc);
		desc.shader_state.addDefine(L"WIDE_EMIT", L"1");
		emit_pipeline_ = device_.getPipelineStateManager().createPipelineState(desc);
	}
	return ready();
}


bool RadeonRaysBLAS::buildShared(D3D12CommandList& commands, IBuffer& binary_arena, Shared& result, Plan& plan)
{
	constexpr auto usage = EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess;
	result.triangle_offset = size_t{ plan.wide_node_capacity } * kSharedWideNodeStride;
	const size_t arena_bytes = result.triangle_offset + size_t{ plan.triangle_capacity } * kSharedWideTriangleStride;
	const size_t geometry_bytes = plan.geometries.size() * sizeof(SharedWideGeometry);
	result.arena = buffers_.allocate({ arena_bytes, 0, sizeof(uint32_t), usage }, "RadeonSharedWideBLAS");
	result.geometries = buffers_.allocate({ geometry_bytes, 0, sizeof(SharedWideGeometry), usage }, "RadeonSharedWideGeometry");
	result.roots = buffers_.allocate({ plan.roots.size() * sizeof(SharedBlasInstance), 0, sizeof(SharedBlasInstance),
		EBufferUsage::kStructured }, "RadeonSharedBLASOffsets");
	if (!result.arena || !result.geometries || !result.roots)
	{
		return false;
	}
#ifndef BOREAL_DEPLOY
	result.memory = counters_.getBufferMemory(*result.arena);
	result.memory += counters_.getBufferMemory(*result.geometries);
	result.record_capacity = plan.wide_node_capacity;
#endif
	const size_t count_bytes = plan.geometries.size() * kSharedWideCounterCount * sizeof(uint32_t);
	result.counts_readback = buffers_.allocate({ count_bytes, 0, 0, EBufferUsage::kCpuRead }, "RadeonSharedWideBuildCounts");
	WideBuildScratch scratch;
	if (!allocateWideScratch(plan.max_triangles, scratch))
	{
		return false;
	}
	if (!commands.uploadBuffer(*result.roots, plan.roots.data(), plan.roots.size() * sizeof(SharedBlasInstance)))
	{
		return false;
	}
	if (!recordSharedWideBuild(commands, binary_arena, result, plan, scratch))
	{
		return false;
	}
	LOG_INFO("Radeon Rays", "Shared compressed BLAS arena: {} bytes, {} unique geometries, {} reserved wide nodes.",
		result.arena->getDesc().size, plan.geometries.size(), plan.wide_node_capacity);
	result.instances = std::move(plan.roots);
	if (result.counts_readback)
	{
		result.build_geometries = std::move(plan.geometries);
	}
	return true;
}


bool RadeonRaysBLAS::recordSharedWideBuild(D3D12CommandList& commands, IBuffer& binary_arena, Shared& result,
	const Plan& plan, const WideBuildScratch& scratch)
{
	const auto& [addresses, counter, sah_plans] = scratch;
	const auto& geometries = plan.geometries;
	const auto& offsets = plan.binary_offsets;
	if (!commands.uploadBuffer(*result.geometries, geometries.data(), geometries.size() * sizeof(SharedWideGeometry)))
	{
		return false;
	}
	using State = EResourceState;
	auto* native = commands.getD3D12CommandList();
	commands.transitionBuffer(*result.arena, State::kCommon, State::kUnorderedAccess);
	commands.transitionBuffer(*result.geometries, State::kShaderResource, State::kUnorderedAccess);
	commands.transitionBuffer(*addresses, State::kCommon, State::kUnorderedAccess);
	commands.transitionBuffer(*sah_plans, State::kCommon, State::kUnorderedAccess);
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
					native->SetComputeRootUnorderedAccessView(1, getBufferGpuAddress(binary_arena) + offsets[i]);
					native->SetComputeRootUnorderedAccessView(2, getBufferGpuAddress(*addresses));
					native->SetComputeRootUnorderedAccessView(3, getBufferGpuAddress(*counter));
				}
				else
				{
					native->SetComputeRootShaderResourceView(1, getBufferGpuAddress(binary_arena) + offsets[i]);
					native->SetComputeRootUnorderedAccessView(2, getBufferGpuAddress(*addresses));
					native->SetComputeRootUnorderedAccessView(3, getBufferGpuAddress(*result.arena) +
						size_t{ geometry.node_offset } * kSharedWideNodeStride);
					native->SetComputeRootUnorderedAccessView(4, getBufferGpuAddress(*counter));
					native->SetComputeRootUnorderedAccessView(5, getBufferGpuAddress(*result.arena) + result.triangle_offset +
						size_t{ geometry.triangle_offset } * kSharedWideTriangleStride);
					native->SetComputeRootUnorderedAccessView(6, getBufferGpuAddress(*result.geometries));
					native->SetComputeRootUnorderedAccessView(7, getBufferGpuAddress(*sah_plans));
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
					else
					{
						commands.bufferUavBarrier(*sah_plans);
					}
				}
			};
			if (geometry.triangle_count > 1)
			{
				PROFILE_GPU(commands, "Optimize binary treelets");
				// The shared-wide path consumes the temporary binary BLAS
				// arena once. Restructure it in place before SAH conversion.
				commands.transitionBuffer(binary_arena, State::kShaderResource, State::kUnorderedAccess);
				dispatch(*treelet_init_pipeline_, true);
				dispatch(*treelet_pipeline_, true);
				commands.transitionBuffer(binary_arena, State::kUnorderedAccess, State::kShaderResource);
			}
			{
				PROFILE_GPU(commands, "SAH wide plan");
				dispatch(*sah_init_pipeline_);
				dispatch(*sah_plan_pipeline_);
			}
			{
				PROFILE_GPU(commands, "Depth-first wide links");
				dispatch(*depth_first_links_pipeline_);
			}
			dispatch(*allocate_pipeline_);
			commands.bufferUavBarrier(*addresses);
			dispatch(*emit_pipeline_);
			commands.bufferUavBarrier(*addresses);
			commands.bufferUavBarrier(*result.arena);
			commands.bufferUavBarrier(*result.geometries);
			if (result.counts_readback)
			{
				commands.transitionBuffer(*counter, State::kUnorderedAccess, State::kCopySrc);
				commands.flushBarriers();
				native->CopyBufferRegion(static_cast<D3D12Buffer&>(*result.counts_readback).getResource(),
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
	commands.transitionBuffer(*sah_plans, State::kUnorderedAccess, State::kCommon);
	commands.transitionBuffer(*result.arena, State::kUnorderedAccess, State::kShaderResource);
	commands.transitionBuffer(*result.geometries, State::kUnorderedAccess, State::kShaderResource);
	return true;
}


void RadeonRaysBLAS::recordSubmission(Shared& hierarchy, FenceValue fence)
{
	if (hierarchy.counts_readback && hierarchy.counts_fence == 0)
	{
		hierarchy.counts_fence = fence;
	}
	pollWideCounts(hierarchy);
}


void RadeonRaysBLAS::pollWideCounts(Shared& hierarchy)
{
	if (!hierarchy.counts_readback || hierarchy.counts_fence == 0 ||
		!device_.isDirectQueueComplete(hierarchy.counts_fence))
	{
		return;
	}
	std::vector<std::array<uint32_t, kSharedWideCounterCount>> counts(hierarchy.build_geometries.size());
	if (!hierarchy.counts_readback->read(counts.data(), counts.size() * sizeof(counts[0])))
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
	LOG_INFO("Radeon Rays", "Treelet optimization: {} restructures in {} completed BLAS passes.", treelet_rewrites, treelet_passes);
	LOG_INFO("Radeon Rays", "SAH wide plan: {} optimized BLASes, {} capacity fallbacks.", sah_count, sah_fallbacks);
	if (sah_incomplete != 0)
	{
		LOG_WARNING("Radeon Rays", "Incomplete SAH plans: {} BLASes used fixed-depth conversion.", sah_incomplete);
	}
	if (violations != 0)
	{
		LOG_WARNING("Radeon Rays", "Shared wide BLAS layout has {} invalid child groups or encodings.", violations);
	}
	else
	{
		LOG_INFO("Radeon Rays", "Shared wide BLAS layout validated: {} wide nodes, all compact child references match.", nodes);
	}
	hierarchy.nodes = nodes;
	hierarchy.leaves = leaves;

#endif
	// Allocation counters are independent of the optional traversal statistics.
	const size_t reserved_nodes = hierarchy.triangle_offset / kSharedWideNodeStride;
	hierarchy.node_counts.reserve(counts.size());
	for (size_t i = 0; i < counts.size(); ++i)
	{
		const auto& geometry = hierarchy.build_geometries[i];
		const size_t end = i + 1 < counts.size() ? hierarchy.build_geometries[i + 1].node_offset : reserved_nodes;
		const uint32_t triangle_count = geometry.triangle_count == 1 ? 0 : geometry.triangle_count;
		if (counts[i][0] > end - geometry.node_offset || counts[i][1] != triangle_count || counts[i][3] != 0)
		{
			hierarchy.node_counts.clear();
			hierarchy.build_geometries.clear();
			LOG_WARNING("Radeon Rays", "Shared wide BLAS compaction skipped because build counters are invalid.");
			break;
		}
		hierarchy.node_counts.push_back(counts[i][0]);
	}
	hierarchy.counts_readback.reset();
}


void RadeonRaysBLAS::tryCompact(D3D12CommandList& commands, Shared& hierarchy)
{
	// Only consume counts polled at submission. Both retirement queues have then
	// collected the completed build before we allocate the compact arena.
	if (hierarchy.node_counts.empty() || hierarchy.compaction_attempt_fence == buffers_.getLastFence())
	{
		return;
	}
	hierarchy.compaction_attempt_fence = buffers_.getLastFence();

	std::vector<uint32_t> node_offsets;
	node_offsets.reserve(hierarchy.node_counts.size());
	uint32_t node_count = 0;
	for (const uint32_t count : hierarchy.node_counts)
	{
		node_offsets.push_back(node_count);
		node_count += count;
	}

	const size_t previous_size = hierarchy.arena->getDesc().size;
	const size_t triangle_bytes = previous_size - hierarchy.triangle_offset;
	const size_t triangle_offset = size_t{ node_count } * kSharedWideNodeStride;
	const size_t compact_size = triangle_offset + triangle_bytes;
	if (compact_size == previous_size)
	{
		hierarchy.build_geometries.clear();
		hierarchy.node_counts.clear();
		return;
	}

	auto arena = buffers_.allocate({ compact_size, 0, sizeof(uint32_t), EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess },
		"RadeonSharedWideBLASCompacted");
	auto roots = buffers_.allocate(hierarchy.roots->getDesc(), "RadeonSharedWideInstancesCompacted");
	if (!arena || !roots)
	{
		return;
	}

	// Child and TLAS addresses are BLAS-local. Only instance arena offsets change.
	std::vector<SharedBlasInstance> relocated_roots = hierarchy.instances;
	for (SharedBlasInstance& root : relocated_roots)
	{
		root.node_offset = node_offsets[root.geometry_index];
	}
	if (!commands.uploadBuffer(*roots, relocated_roots.data(), relocated_roots.size() * sizeof(SharedBlasInstance)))
	{
		return;
	}

	PROFILE_GPU(commands, "Compact shared BLAS arena");
	using State = EResourceState;
	auto* native = commands.getD3D12CommandList();
	auto* old_resource = static_cast<D3D12Buffer&>(*hierarchy.arena).getResource();
	auto* new_resource = static_cast<D3D12Buffer&>(*arena).getResource();
	commands.transitionBuffer(*roots, State::kShaderResource, State::kCommon);
	commands.transitionBuffer(*hierarchy.arena, State::kCommon, State::kCopySrc);
	commands.transitionBuffer(*arena, State::kCommon, State::kCopyDest);
	commands.flushBarriers();
	for (size_t i = 0; i < hierarchy.node_counts.size(); ++i)
	{
		const size_t bytes = size_t{ hierarchy.node_counts[i] } * kSharedWideNodeStride;
		if (bytes != 0)
		{
			native->CopyBufferRegion(new_resource, size_t{ node_offsets[i] } * kSharedWideNodeStride,
				old_resource, size_t{ hierarchy.build_geometries[i].node_offset } * kSharedWideNodeStride, bytes);
		}
	}
	native->CopyBufferRegion(new_resource, triangle_offset, old_resource, hierarchy.triangle_offset, triangle_bytes);
	commands.transitionBuffer(*hierarchy.arena, State::kCopySrc, State::kCommon);
	commands.transitionBuffer(*arena, State::kCopyDest, State::kCommon);

	// Keep the source resources alive until the direct-queue copy has completed.
	buffers_.replace(hierarchy.arena, std::move(arena));
	buffers_.replace(hierarchy.roots, std::move(roots));
	hierarchy.instances = std::move(relocated_roots);
	hierarchy.triangle_offset = triangle_offset;
#ifndef BOREAL_DEPLOY
	hierarchy.memory = counters_.getBufferMemory(*hierarchy.arena);
	hierarchy.memory += counters_.getBufferMemory(*hierarchy.geometries);
	hierarchy.record_capacity = node_count;
#endif
	hierarchy.build_geometries.clear();
	hierarchy.node_counts.clear();
	LOG_INFO("Radeon Rays", "Shared wide BLAS compacted from {} to {} bytes ({} wide nodes).",
		previous_size, compact_size, node_count);
}

}  // namespace render
