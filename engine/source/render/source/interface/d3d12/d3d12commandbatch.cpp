#include "d3d12commandbatch.hpp"
#include "d3d12commandlist.hpp"

#ifndef BOREAL_DEPLOY
#include <engine/core/utility/debugstats.h>
#endif
#ifdef BOREAL_PROFILING
#include "debug/gpucommandlistprofiler.hpp"
#endif


namespace render {

#ifndef BOREAL_DEPLOY
static void recordSubmissionStats(int64_t draw_call_count, int64_t triangle_count, int64_t compute_dispatch_count,
	const BarrierStats& barriers)
{
	static core::DebugStat& draw_calls = core::DebugStats::registerStat("Render Device", "Draw calls", core::EDebugStatType::kFrameCounter, "Render Device/Draw calls");
	static core::DebugStat& triangles =
		core::DebugStats::registerStat("Render Device", "Triangles submitted", core::EDebugStatType::kFrameCounter, "Render Device/Triangles submitted");
	static core::DebugStat& compute_dispatches =
		core::DebugStats::registerStat("Render Device", "Compute dispatches", core::EDebugStatType::kFrameCounter, "Render Device/Compute dispatches");
	static core::DebugStat& transitions =
		core::DebugStats::registerStat("Render Device", "Texture transitions", core::EDebugStatType::kFrameCounter, "Render Device/Texture transitions");
	static core::DebugStat& skipped =
		core::DebugStats::registerStat("Render Device", "Texture transitions skipped", core::EDebugStatType::kFrameCounter, "Render Device/Texture transitions skipped");
	static core::DebugStat& batches =
		core::DebugStats::registerStat("Render Device", "Resource barrier batches", core::EDebugStatType::kFrameCounter, "Render Device/Resource barrier batches");
	static core::DebugStat& corrections =
		core::DebugStats::registerStat("Render Device", "Texture state corrections", core::EDebugStatType::kFrameCounter, "Render Device/Texture state corrections");
	static core::DebugStat& buffer_transitions =
		core::DebugStats::registerStat("Render Device", "Buffer transitions", core::EDebugStatType::kFrameCounter, "Render Device/Buffer transitions");
	static core::DebugStat& buffer_skipped =
		core::DebugStats::registerStat("Render Device", "Buffer transitions skipped", core::EDebugStatType::kFrameCounter, "Render Device/Buffer transitions skipped");
	static core::DebugStat& buffer_corrections =
		core::DebugStats::registerStat("Render Device", "Buffer state corrections", core::EDebugStatType::kFrameCounter, "Render Device/Buffer state corrections");
	static core::DebugStat& uav =
		core::DebugStats::registerStat("Render Device", "UAV barriers", core::EDebugStatType::kFrameCounter, "Render Device/UAV barriers");
	draw_calls.add(draw_call_count);
	triangles.add(triangle_count);
	transitions.add(barriers.transitions);
	skipped.add(barriers.skipped);
	batches.add(barriers.batches);
	corrections.add(barriers.corrections);
	buffer_transitions.add(barriers.buffer_transitions);
	buffer_skipped.add(barriers.buffer_skipped);
	buffer_corrections.add(barriers.buffer_corrections);
	uav.add(barriers.uav);
	compute_dispatches.add(compute_dispatch_count);
}
#endif


D3D12_RESOURCE_STATES D3D12CommandBatch::pendingState(ID3D12Resource* resource, D3D12_RESOURCE_STATES fallback) const
{
	const auto it = states_.find(resource);
	return it == states_.end() ? fallback : it->second.current;
}


D3D12ResourceStateTracker::Submission D3D12CommandBatch::publish(D3D12CommandList& list)
{
	return list.state_tracker_.publish(states_);
}


D3D12ResourceStateTracker::Submission D3D12CommandBatch::prepare(
	D3D12ResourceStateTracker::Dependencies& waits, ECommandListType type) const
{
	return D3D12ResourceStateTracker::prepare(states_, waits, type);
}


void D3D12CommandBatch::commit(QueueFence fence)
{
	for (const auto& [resource, entry] : states_)
	{
		entry.timeline->last_use = fence;
		if (entry.texture)
		{
			const auto end = fence.queue == ECommandListType::kCopy ? D3D12_RESOURCE_STATE_COMMON : entry.current;
			entry.timeline->state.store(end, std::memory_order_relaxed);
		}
	}
}


void D3D12CommandBatch::prepend(D3D12CommandList& list)
{
	lists_.insert(lists_.begin(), list);
	native_lists_.insert(native_lists_.begin(), list.getD3D12CommandList());
}


void D3D12CommandBatch::append(D3D12CommandList& list)
{
	lists_.push_back(list);
	native_lists_.push_back(list.getD3D12CommandList());
}


void D3D12CommandBatch::recordSubmission(FenceValue fence)
{
#ifndef BOREAL_DEPLOY
	int64_t draw_call_count = 0;
	int64_t triangle_count = 0;
	int64_t compute_dispatch_count = 0;
	BarrierStats barriers;
#endif
	for (D3D12CommandList& command_list : lists_)
	{
#ifdef BOREAL_PROFILING
		GpuCommandListProfiler::recordSubmissionOrder(command_list);
#endif
#ifndef BOREAL_DEPLOY
		draw_call_count += command_list.draw_call_count_;
		triangle_count += command_list.triangle_count_;
		const auto& stats = command_list.state_tracker_.getStats();
		barriers.transitions += stats.transitions;
		barriers.skipped += stats.skipped;
		barriers.batches += stats.batches;
		barriers.corrections += stats.corrections;
		barriers.buffer_transitions += stats.buffer_transitions;
		barriers.buffer_skipped += stats.buffer_skipped;
		barriers.buffer_corrections += stats.buffer_corrections;
		barriers.uav += stats.uav;
		compute_dispatch_count += command_list.compute_dispatch_count_;
#endif
		command_list.recordDescriptorTableUsage(fence);
	}
#ifndef BOREAL_DEPLOY
	if (draw_call_count != 0 || compute_dispatch_count != 0 || barriers.batches != 0 || barriers.skipped != 0 || barriers.buffer_skipped != 0)
	{
		recordSubmissionStats(draw_call_count, triangle_count, compute_dispatch_count, barriers);
	}
#endif
}


void D3D12CommandBatch::reset()
{
	// Ordinary buffers decay to COMMON. DXR result state is permanent and its last-use fence lives on the timeline.
	states_.clear();
	lists_.clear();
	native_lists_.clear();
}

}  // namespace render
