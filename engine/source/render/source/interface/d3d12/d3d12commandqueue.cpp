#include "d3d12commandqueue.hpp"
#include "d3d12common.hpp"
#include "d3d12commandlist.hpp"
#include "d3d12fence.hpp"
#include "d3d12renderdevice.hpp"
#include "interface/fence.hpp"

#include <engine/core/utility/enum.h>

#ifndef BOREAL_DEPLOY
#include <engine/core/utility/debugstats.h>
#endif

#ifdef BOREAL_PROFILING
#include "debug/gpucommandlistprofiler.hpp"

#include <engine/core/utility/profilerinterface.h>

#include <atomic>
#endif

#include <algorithm>
#include <iterator>


namespace render {

static constexpr utility::EnumMapping<ECommandListType, D3D12_COMMAND_LIST_TYPE > kD3D12CommandListTypeMapping[] = {
	{ ECommandListType::kDirect,  D3D12_COMMAND_LIST_TYPE_DIRECT },
	{ ECommandListType::kCompute, D3D12_COMMAND_LIST_TYPE_COMPUTE },
	{ ECommandListType::kCopy,    D3D12_COMMAND_LIST_TYPE_COPY }
};


static constexpr utility::EnumMapping<ECommandListType, const char*> kCommandListTypeNamesMapping[] = {
	{ ECommandListType::kDirect,  "Direct" },
	{ ECommandListType::kCompute, "Compute" },
	{ ECommandListType::kCopy,    "Copy" }
};


#ifdef BOREAL_PROFILING
static constexpr const char* kGpuQueueNames[] = { "D3D12 Direct", "D3D12 Compute", "D3D12 Copy" };
static constexpr uint64_t kGpuCalibrationIntervalMs = 1000;
static std::atomic<uint64_t> next_gpu_queue_id{1};
#endif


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


template<ECommandListType kType>
std::unique_ptr<D3D12CommandQueue<kType>> D3D12CommandQueue<kType>::create(IRenderDevice& render_device)
{
	ID3D12Device9* device = static_cast<D3D12RenderDevice&>(render_device).getD3D12Device();

	D3D12_COMMAND_QUEUE_DESC queue_desc = {};
	queue_desc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
	queue_desc.Type = kD3D12CommandListTypeMapping[static_cast<size_t>(kType)].value;

	Microsoft::WRL::ComPtr<ID3D12CommandQueue> command_queue;
	D3D12_ASSERT_RETURN_NULL(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&command_queue)));

	std::unique_ptr<D3D12Fence> fence = D3D12Fence::create(render_device);
	ASSERT_MSG_RETURN_NULL(fence, "Failed to create fence for D3D12CommandQueue");

	std::unique_ptr<D3D12CommandListPool<kType>> command_list_pool = D3D12CommandListPool<kType>::create(render_device);
	ASSERT_MSG_RETURN_NULL(command_list_pool, "D3D12RenderDevice: failed to create command list pool");

	return std::unique_ptr<D3D12CommandQueue<kType>>(
		new D3D12CommandQueue<kType>(command_queue.Detach(), std::move(fence), std::move(command_list_pool)));
}


template<ECommandListType kType>
ICommandList& D3D12CommandQueue<kType>::acquireCommandList(const std::string& name)
{
	const std::lock_guard<std::mutex> lock(submission_mutex_);
	return acquireLocked(name);
}


template<ECommandListType kType>
D3D12CommandList& D3D12CommandQueue<kType>::acquireLocked(const std::string& name)
{
	const FenceValue completed_value = fence_->getCompletedValue();
#ifdef BOREAL_PROFILING
	updateGpuCalibration();
	command_list_pool_->collectCompletedGpuTimings(completed_value, gpu_queue_timing_);
#endif
	D3D12CommandList& command_list = command_list_pool_->acquire(name, completed_value);
#ifdef BOREAL_PROFILING
	command_list.setProfiler(profiler_);
#endif
	return command_list;
}


template<ECommandListType kType>
FenceValue D3D12CommandQueue<kType>::executePendingCommandLists()
{
	const std::lock_guard<std::mutex> lock(submission_mutex_);
	if (d3d12_pending_command_lists_.empty())
	{
		return 0;
	}

	command_queue_->ExecuteCommandLists(static_cast<UINT>(d3d12_pending_command_lists_.size()), d3d12_pending_command_lists_.data());
	
	if constexpr (kType == ECommandListType::kDirect)
	{
		pending_buffer_states_.clear();
	}
	const FenceValue signal_value = fence_->signalOnGpu(command_queue_);
#ifndef BOREAL_DEPLOY
	int64_t draw_call_count = 0;
	int64_t triangle_count = 0;
	int64_t compute_dispatch_count = 0;
	BarrierStats barriers;
#endif
	for (D3D12CommandList& command_list : pending_command_lists_)
	{
#ifdef BOREAL_PROFILING
		GpuCommandListProfiler::recordSubmissionOrder(command_list);
#endif
#ifndef BOREAL_DEPLOY
		draw_call_count += command_list.draw_call_count_;
		triangle_count += command_list.triangle_count_;
		barriers.transitions += command_list.barrier_stats_.transitions;
		barriers.skipped += command_list.barrier_stats_.skipped;
		barriers.batches += command_list.barrier_stats_.batches;
		barriers.corrections += command_list.barrier_stats_.corrections;
		barriers.buffer_transitions += command_list.barrier_stats_.buffer_transitions;
		barriers.buffer_skipped += command_list.barrier_stats_.buffer_skipped;
		barriers.buffer_corrections += command_list.barrier_stats_.buffer_corrections;
		barriers.uav += command_list.barrier_stats_.uav;
		compute_dispatch_count += command_list.compute_dispatch_count_;
#endif
		command_list.recordDescriptorTableUsage(signal_value);
	}
#ifndef BOREAL_DEPLOY
	if (draw_call_count != 0 || compute_dispatch_count != 0 || barriers.batches != 0 || barriers.skipped != 0 || barriers.buffer_skipped != 0)
	{
		recordSubmissionStats(draw_call_count, triangle_count, compute_dispatch_count, barriers);
	}
#endif
	command_list_pool_->release(pending_command_lists_, signal_value);

	pending_command_lists_.clear();
	d3d12_pending_command_lists_.clear();
	return signal_value;
}


template<ECommandListType kType>
D3D12_RESOURCE_STATES D3D12CommandQueue<kType>::pendingBufferState(ID3D12Resource* resource)
{
	const std::lock_guard<std::mutex> lock(submission_mutex_);
	const auto it = pending_buffer_states_.find(resource);
	return it == pending_buffer_states_.end() ? D3D12_RESOURCE_STATE_COMMON : it->second;
}


template<ECommandListType kType>
void D3D12CommandQueue<kType>::addPendingCommandList(ICommandList& command_list)
{
	const std::lock_guard<std::mutex> lock(submission_mutex_);
	D3D12CommandList& d3d12_command_list = static_cast<D3D12CommandList&>(command_list);
	if constexpr (kType == ECommandListType::kDirect)
	{
		std::vector<D3D12_RESOURCE_BARRIER> corrections;
		std::vector<const D3D12Texture*> targets;
		d3d12_command_list.publishTextureStates(corrections, targets);
#ifndef BOREAL_DEPLOY
		const auto texture_count = static_cast<int64_t>(corrections.size());
#endif
		for (const auto& [resource, entry] : d3d12_command_list.buffer_states_)
		{
			auto& submitted = pending_buffer_states_[resource];
			if (entry.automatic_entry && submitted != entry.initial)
			{
				D3D12_RESOURCE_BARRIER barrier{};
				barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
				barrier.Transition = { resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, submitted, entry.initial };
				corrections.push_back(barrier);
			}
			submitted = entry.current;
		}
		if (!corrections.empty() || !targets.empty())
		{
			// Keep the prologue adjacent to its list and retire both on the same fence.
			auto& prologue = acquireLocked("Resource initialization and transitions");
			prologue.beginRecording();
			prologue.initializeTargets(targets);
			if (!corrections.empty())
			{
				prologue.getD3D12CommandList()->ResourceBarrier(static_cast<UINT>(corrections.size()), corrections.data());
#ifndef BOREAL_DEPLOY
				auto& stats = prologue.barrier_stats_;
				++stats.batches;
				stats.corrections = texture_count;
				stats.transitions += texture_count;
				stats.buffer_transitions = stats.buffer_corrections = static_cast<int64_t>(corrections.size()) - texture_count;
#endif
			}
			prologue.endRecording();
			pending_command_lists_.push_back(prologue);
			d3d12_pending_command_lists_.push_back(prologue.getD3D12CommandList());
		}
	}
	pending_command_lists_.push_back(d3d12_command_list);
	d3d12_pending_command_lists_.push_back(d3d12_command_list.getD3D12CommandList());
}


template<ECommandListType kType>
void D3D12CommandQueue<kType>::waitValue(FenceValue value)
{
	fence_->waitValueOnCpu(value);
}


template<ECommandListType kType>
void D3D12CommandQueue<kType>::waitGpuIdle()
{
	FenceValue signal_value;
	{
		const std::lock_guard<std::mutex> lock(submission_mutex_);
		signal_value = fence_->signalOnGpu(command_queue_);
	}
	if (signal_value != kInvalidFenceValue)
	{
		fence_->waitValueOnCpu(signal_value);
	}
#ifdef BOREAL_PROFILING
	collectGpuTimings();
#endif
}


#ifdef BOREAL_PROFILING
template<ECommandListType kType>
void D3D12CommandQueue<kType>::setProfiler(core::IProfiler* profiler)
{
	ASSERT_MSG_RETURN_VOID(!profiler_, "The profiler must be configured before recording commands");
	if (!profiler)
	{
		return;
	}
	if constexpr (kType == ECommandListType::kCopy)
	{
		Microsoft::WRL::ComPtr<ID3D12Device> device;
		D3D12_FEATURE_DATA_D3D12_OPTIONS3 options = {};
		if (FAILED(command_queue_->GetDevice(IID_PPV_ARGS(&device))) ||
			FAILED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS3, &options, sizeof(options))) ||
			!options.CopyQueueTimestampQueriesSupported)
		{
			return;
		}
	}
	LARGE_INTEGER cpu_frequency = {};
	if (FAILED(command_queue_->GetTimestampFrequency(&gpu_queue_timing_.gpu_frequency)) || gpu_queue_timing_.gpu_frequency == 0 ||
		!QueryPerformanceFrequency(&cpu_frequency) || cpu_frequency.QuadPart <= 0)
	{
		return;
	}
	gpu_queue_timing_.id = next_gpu_queue_id.fetch_add(1, std::memory_order_relaxed);
	gpu_queue_timing_.api = core::EGpuApi::kD3D12;
	gpu_queue_timing_.name = kGpuQueueNames[static_cast<size_t>(kType)];
	gpu_queue_timing_.cpu_frequency = static_cast<uint64_t>(cpu_frequency.QuadPart);
	profiler_ = profiler;
}


template<ECommandListType kType>
void D3D12CommandQueue<kType>::collectGpuTimings()
{
	const std::lock_guard<std::mutex> lock(submission_mutex_);
	updateGpuCalibration();
	command_list_pool_->collectCompletedGpuTimings(fence_->getCompletedValue(), gpu_queue_timing_);
}
#endif


template<ECommandListType kType>
D3D12CommandQueue<kType>::~D3D12CommandQueue()
{
	waitGpuIdle();
#ifdef BOREAL_PROFILING
	if (profiler_)
	{
		profiler_->releaseGpuQueue(gpu_queue_timing_.id);
	}
#endif
	command_list_pool_.reset();
	D3D12_SAFE_RELEASE(command_queue_);
}


template<ECommandListType kType>
D3D12CommandQueue<kType>::D3D12CommandQueue(
	ID3D12CommandQueue* command_queue,
	std::unique_ptr<D3D12Fence>&& fence,
	std::unique_ptr<D3D12CommandListPool<kType>>&& command_list_pool_)
	: command_queue_(command_queue)
	, fence_(std::move(fence))
	, command_list_pool_(std::move(command_list_pool_))
{}


#ifdef BOREAL_PROFILING
template<ECommandListType kType>
void D3D12CommandQueue<kType>::updateGpuCalibration()
{
	if (!profiler_)
	{
		return;
	}
	const uint64_t capture_id = profiler_->getCaptureId();
	if (capture_id == 0)
	{
		gpu_queue_timing_.calibration = {};
		return;
	}
	const uint64_t now_ms = GetTickCount64();
	if (capture_id != gpu_queue_timing_.calibration.capture_id)
	{
		gpu_queue_timing_.calibration = {};
	}
	else if (now_ms < next_gpu_calibration_ms_)
	{
		return;
	}
	uint64_t gpu_ticks = 0;
	uint64_t cpu_ticks = 0;
	if (SUCCEEDED(command_queue_->GetClockCalibration(&gpu_ticks, &cpu_ticks)))
	{
		gpu_queue_timing_.calibration = { capture_id, gpu_ticks, cpu_ticks, profiler_->getCpuTimestamp() };
	}
	next_gpu_calibration_ms_ = now_ms + kGpuCalibrationIntervalMs;
}
#endif


template<ECommandListType kType>
void D3D12CommandQueue<kType>::setGpuDebugName()
{
	SET_D3D12_RESOURCE_DEBUG_NAME(command_queue_, "D3D12CommandQueue<%s>::command_queue_",
		kCommandListTypeNamesMapping[static_cast<size_t>(kType)].value);
}


template class D3D12CommandQueue<ECommandListType::kDirect>;
template class D3D12CommandQueue<ECommandListType::kCompute>;
template class D3D12CommandQueue<ECommandListType::kCopy>;

}  // namespace render
