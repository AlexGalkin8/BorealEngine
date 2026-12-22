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
	static core::DebugStat& draw_calls = core::DebugStats::registerStat("RHI", "Draw calls", core::EDebugStatType::kFrameCounter, "RHI/Draw calls");
	static core::DebugStat& triangles =
		core::DebugStats::registerStat("RHI", "Triangles submitted", core::EDebugStatType::kFrameCounter, "RHI/Triangles submitted");
	static core::DebugStat& compute_dispatches =
		core::DebugStats::registerStat("RHI", "Compute dispatches", core::EDebugStatType::kFrameCounter, "RHI/Compute dispatches");
	static core::DebugStat& transitions =
		core::DebugStats::registerStat("RHI", "Texture transitions", core::EDebugStatType::kFrameCounter, "RHI/Texture transitions");
	static core::DebugStat& skipped =
		core::DebugStats::registerStat("RHI", "Texture transitions skipped", core::EDebugStatType::kFrameCounter, "RHI/Texture transitions skipped");
	static core::DebugStat& batches =
		core::DebugStats::registerStat("RHI", "Resource barrier batches", core::EDebugStatType::kFrameCounter, "RHI/Resource barrier batches");
	static core::DebugStat& corrections =
		core::DebugStats::registerStat("RHI", "Texture state corrections", core::EDebugStatType::kFrameCounter, "RHI/Texture state corrections");
	static core::DebugStat& buffer_transitions =
		core::DebugStats::registerStat("RHI", "Buffer transitions", core::EDebugStatType::kFrameCounter, "RHI/Buffer transitions");
	static core::DebugStat& buffer_skipped =
		core::DebugStats::registerStat("RHI", "Buffer transitions skipped", core::EDebugStatType::kFrameCounter, "RHI/Buffer transitions skipped");
	static core::DebugStat& buffer_corrections =
		core::DebugStats::registerStat("RHI", "Buffer state corrections", core::EDebugStatType::kFrameCounter, "RHI/Buffer state corrections");
	static core::DebugStat& uav =
		core::DebugStats::registerStat("RHI", "UAV barriers", core::EDebugStatType::kFrameCounter, "RHI/UAV barriers");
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


D3D12_RESOURCE_STATES D3D12CommandBatch::pendingBufferState(ID3D12Resource* resource) const
{
	const auto it = buffer_states_.find(resource);
	return it == buffer_states_.end() ? D3D12_RESOURCE_STATE_COMMON : it->second;
}


D3D12ResourceStateTracker::Submission D3D12CommandBatch::publish(D3D12CommandList& list)
{
	return list.state_tracker_.publish(buffer_states_);
}


void D3D12CommandBatch::append(D3D12CommandList& list)
{
	lists_.push_back(list);
	native_lists_.push_back(list.getD3D12CommandList());
}


void D3D12CommandBatch::execute(ID3D12CommandQueue& queue) const
{
	queue.ExecuteCommandLists(static_cast<UINT>(native_lists_.size()), native_lists_.data());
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
	// DEFAULT buffers decay to COMMON between executions.
	buffer_states_.clear();
	lists_.clear();
	native_lists_.clear();
}

}  // namespace render
