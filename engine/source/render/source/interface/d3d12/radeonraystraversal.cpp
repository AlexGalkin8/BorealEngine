#include "radeonraystraversal.hpp"

#include "d3d12buffer.hpp"
#include "d3d12commandlist.hpp"
#include "d3d12common.hpp"
#include "d3d12widebvh.hpp"
#include "pipelinestatemanager.hpp"
#include "radeonraysstats.hpp"
#include "../../../../../shaders/shared/ray_traversal.hlsli"

#include <engine/core/utility/log.h>
#include <engine/render/debug/gpuprofiler.h>

#include <algorithm>


namespace render {

namespace {

static_assert((kRayIndexHeaderWords - kRayDispatchWord) * sizeof(uint32_t) == sizeof(D3D12_DISPATCH_ARGUMENTS));
constexpr uint32_t kInstanceRemapSlot = 10;
constexpr uint32_t kPrimitiveRemapSlot = 11;

constexpr uint32_t traversalCounterSlot(bool closest_hit)
{
	return closest_hit ? kPrimitiveRemapSlot + 1 : kInstanceRemapSlot;
}

}  // namespace


RadeonRaysTraversal::RadeonRaysTraversal(IPipelineStateManager& pipeline_state_manager, RadeonRaysContext& sdk)
	: pipeline_state_manager_(pipeline_state_manager)
	, sdk_(sdk)
{
}


bool RadeonRaysTraversal::prepareSharedTracePipelines(bool world_only)
{
	for (const bool closest : { false, true })
	{
		for (const bool indirect : { false, true })
		{
			IPipelineState* pipeline = prepareSharedWideTrace(closest, indirect, world_only, false);
			if (!pipeline)
			{
				return false;
			}
		}
	}
	return true;
}


IPipelineState* RadeonRaysTraversal::prepareSharedWideTrace(bool closest_hit, bool indirect, bool world_only, bool sample_traversal)
{
	const size_t index = (closest_hit ? 0u : 1u) | (indirect ? 2u : 0u) | (world_only ? 4u : 0u) |
		(sample_traversal ? 8u : 0u);
	auto*& pipeline = shared_wide_trace_pipelines_[index];
	if (!pipeline)
	{
		ComputePipelineDesc desc{};
		desc.shader_state.shader_name = "raytracing/traversal/radeon_shared_wide_trace";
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
		desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, 6);
		for (uint32_t slot = 0; slot < 4; ++slot)
		{
			desc.resource_layout_state[slot + 1] = RootParameter::makeSRVDescriptor(slot);
		}
		desc.resource_layout_state[5] = RootParameter::makeUAVDescriptor(0);
		desc.resource_layout_state[6] = RootParameter::makeSRVDescriptor(6);
		for (uint32_t slot = 2; slot < 5; ++slot)
		{
			desc.resource_layout_state[slot + 5] = RootParameter::makeUAVDescriptor(slot);
		}
		if (closest_hit)
		{
			desc.resource_layout_state[kInstanceRemapSlot] = RootParameter::makeSRVDescriptor(4);
			desc.resource_layout_state[kPrimitiveRemapSlot] = RootParameter::makeSRVDescriptor(5);
		}
		if (sample_traversal)
		{
			desc.shader_state.addDefine(L"RAY_TRACE_SAMPLE_TRAVERSAL", L"1");
			desc.resource_layout_state[traversalCounterSlot(closest_hit)] = RootParameter::makeUAVDescriptor(5);
		}
		pipeline = pipeline_state_manager_.createPipelineState(desc);
	}
	return pipeline;
}



bool RadeonRaysTraversal::prepare(Dispatch& trace)
{
	const bool indirect = trace.active_count != nullptr;
	if (trace.scene && trace.scene->hierarchy)
	{
		const bool world_only = trace.scene->first_world_instance == 0;
		trace.shared_pipeline = prepareSharedWideTrace(trace.closest_hit, indirect, world_only, trace.counters != nullptr);
		if (!trace.shared_pipeline && trace.counters)
		{
			trace.counters = nullptr;
			trace.shared_pipeline = prepareSharedWideTrace(trace.closest_hit, indirect, world_only, false);
		}
		if (!trace.shared_pipeline)
		{
			LOG_WARNING("Radeon Rays", "Engine traversal unavailable for suballocated BLAS.");
			return false;
		}
		return true;
	}
	if (trace.wide)
	{
		return true;
	}

	auto& bindings = trace.bindings;
	if (!trace.scene)
	{
		bindings.geometry = sdk_.wrapBuffer(trace.geometry);
	}
	bindings.rays = sdk_.wrapBuffer(trace.rays, trace.ray_offset);
	bindings.hits = sdk_.wrapBuffer(trace.hits, trace.hit_offset);
	bindings.scratch = sdk_.wrapBuffer(trace.scratch);
	if (indirect)
	{
		bindings.indirect_count = sdk_.wrapBuffer(*trace.active_count);
	}
	bindings.stream = sdk_.wrapCommands(trace.commands);
	return (trace.scene || bindings.geometry) && bindings.rays && bindings.hits && bindings.scratch &&
		bindings.stream && (!indirect || bindings.indirect_count);
}


bool RadeonRaysTraversal::execute(const Dispatch& trace) const
{
	using State = EResourceState;
	auto& commands = trace.commands;
	commands.transitionBuffer(trace.scratch, State::kCommon, State::kUnorderedAccess);
	bool success = true;
	{
		PROFILE_GPU(commands, "BVH traversal");
		if (trace.wide)
		{
			PROFILE_GPU(commands, trace.wide->getName());
			trace.wide->trace(commands, trace.rays, trace.hits, trace.scratch, trace.active_count, trace.count,
				trace.ray_offset, trace.hit_offset, trace.closest_hit);
		}
		else if (trace.shared_pipeline)
		{
			PROFILE_GPU(commands, "Shared Compressed BLAS");
			dispatchSharedWideTrace(trace);
		}
		else
		{
			const auto* handle = trace.scene ? &trace.scene->handle : nullptr;
			commands.flushBarriers();
			success = sdk_.trace(trace.bindings, handle, trace.count, trace.closest_hit);
		}
	}
	// The SDK binds a native compute root signature, bypassing the command list cache.
	if (trace.scene && !trace.shared_pipeline)
	{
		commands.restoreDescriptorHeap();
	}
	else
	{
		commands.invalidateComputeBindings();
	}
	commands.transitionBuffer(trace.scratch, State::kUnorderedAccess, State::kCommon);
	return success;
}


void RadeonRaysTraversal::dispatchSharedWideTrace(const Dispatch& trace) const
{
	auto& commands = trace.commands;
	const auto& scene = *trace.scene;
	using State = EResourceState;
	const auto& hierarchy = *scene.hierarchy;
	IBuffer* const inputs[] = { hierarchy.nodes.get(), hierarchy.blas.roots.get(), hierarchy.blas.arena.get(),
		trace.closest_hit ? scene.hit_remap : nullptr, trace.closest_hit ? scene.primitive_remap : nullptr };
	for (IBuffer* buffer : inputs)
	{
		if (buffer) commands.transitionBuffer(*buffer, State::kCommon, State::kShaderResource);
	}
	// Indexed compaction already transitioned the argument buffer for both reads.
	// Packed batches supply just a count and use the same bounded dispatch as direct traces.
	if (trace.active_count && !trace.indexed)
	{
		commands.transitionBuffer(*trace.active_count, State::kUnorderedAccess, State::kShaderResource);
	}
	commands.setPipelineState(*trace.shared_pipeline);
	auto* native = commands.getD3D12CommandList();
	const uint32_t constants[] = { trace.count, scene.first_world_instance, hierarchy.shared_node_bits,
		scene.instance_count, trace.indexed ? 1u : 0u, trace.closest_hit ? scene.getPrimitiveRemapCount() : 0u };
	commands.setComputeRoot32BitConstants(0, 6, constants);
	native->SetComputeRootShaderResourceView(1, getBufferGpuAddress(*hierarchy.nodes));
	native->SetComputeRootShaderResourceView(2, getBufferGpuAddress(*hierarchy.blas.roots));
	native->SetComputeRootShaderResourceView(3, getBufferGpuAddress(*hierarchy.blas.arena));
	native->SetComputeRootShaderResourceView(4, getBufferGpuAddress(*hierarchy.blas.arena) + hierarchy.blas.triangle_offset);
	native->SetComputeRootUnorderedAccessView(5, getBufferGpuAddress(trace.geometry) + hierarchy.transform_offset);
	native->SetComputeRootShaderResourceView(6, getBufferGpuAddress(trace.active_count ? *trace.active_count : *hierarchy.nodes));
	native->SetComputeRootUnorderedAccessView(7, getBufferGpuAddress(trace.rays) + trace.ray_offset);
	native->SetComputeRootUnorderedAccessView(8, getBufferGpuAddress(trace.hits) + trace.hit_offset);
	native->SetComputeRootUnorderedAccessView(9, getBufferGpuAddress(trace.scratch));
	if (trace.closest_hit)
	{
		IBuffer& primitives = scene.primitive_remap ? *scene.primitive_remap : *scene.hit_remap;
		native->SetComputeRootShaderResourceView(kInstanceRemapSlot, getBufferGpuAddress(*scene.hit_remap));
		native->SetComputeRootShaderResourceView(kPrimitiveRemapSlot, getBufferGpuAddress(primitives));
	}
#ifndef BOREAL_DEPLOY
	if (trace.counters)
	{
		trace.counters->bindTraversalCounters(commands, traversalCounterSlot(trace.closest_hit));
	}
#endif
	if (trace.indexed)
	{
		commands.dispatchIndirect(*trace.active_count, kRayDispatchWord * sizeof(uint32_t));
	}
	else
	{
		const uint32_t slots = std::min(trace.count, kSharedWideStackSlots);
		commands.dispatch((slots + kWideTraceGroupSize - 1) / kWideTraceGroupSize, 1, 1);
	}
	for (IBuffer* buffer : inputs)
	{
		if (buffer) commands.transitionBuffer(*buffer, State::kShaderResource, State::kCommon);
	}
	commands.bufferUavBarrier(trace.hits);
	commands.bufferUavBarrier(trace.scratch);
}


}  // namespace render
