#include "d3d12commandqueue.hpp"
#include "d3d12common.hpp"
#include "d3d12commandlist.hpp"
#include "d3d12fence.hpp"
#include "d3d12renderdevice.hpp"
#include "interface/fence.hpp"

#include <engine/core/utility/enum.h>

#ifdef BOREAL_PROFILING
#include <engine/core/utility/profilerinterface.h>
#include <engine/core/utility/profiler.h>

#include <atomic>
#endif

#include <utility>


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


template<ECommandListType kType>
std::unique_ptr<D3D12CommandQueue<kType>> D3D12CommandQueue<kType>::create(IRenderDevice& render_device)
{
	ID3D12Device9* device = static_cast<D3D12RenderDevice&>(render_device).getD3D12Device();

	D3D12_COMMAND_QUEUE_DESC queue_desc = {};
	queue_desc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
	queue_desc.Type = kD3D12CommandListTypeMapping[static_cast<size_t>(kType)].value;

	Microsoft::WRL::ComPtr<ID3D12CommandQueue> command_queue;
	D3D12_ASSERT_RETURN_NULL(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&command_queue)));

	std::unique_ptr<D3D12Fence> fence = D3D12Fence::create(render_device, static_cast<D3D12RenderDevice&>(render_device).submissionThread());
	ASSERT_MSG_RETURN_NULL(fence, "Failed to create fence for D3D12CommandQueue");

	std::unique_ptr<D3D12CommandListPool<kType>> command_list_pool = D3D12CommandListPool<kType>::create(render_device);
	ASSERT_MSG_RETURN_NULL(command_list_pool, "D3D12RenderDevice: failed to create command list pool");

	return std::unique_ptr<D3D12CommandQueue<kType>>(
		new D3D12CommandQueue<kType>(std::move(command_queue), std::move(fence), std::move(command_list_pool)));
}


template<ECommandListType kType>
D3D12CommandList* D3D12CommandQueue<kType>::acquireCommandList(const std::string& name)
{
	const std::lock_guard<std::mutex> lock(submission_mutex_);
	return acquireLocked(name);
}


template<ECommandListType kType>
D3D12CommandList* D3D12CommandQueue<kType>::acquireLocked(const std::string& name)
{
	collectCompletedLocked();
	D3D12CommandList* command_list = command_list_pool_->acquire(name);
	if (!command_list) return nullptr;
#ifdef BOREAL_PROFILING
	command_list->setProfiler(profiler_);
#endif
	return command_list;
}


template<ECommandListType kType>
D3D12CommandList* D3D12CommandQueue<kType>::recordPrologue(const D3D12ResourceStateTracker::Submission& submission)
{
	auto* prologue = acquireLocked("Resource initialization and transitions");
	if (!prologue || !prologue->beginRecording()) return nullptr;
	prologue->state_tracker_.recordPrologue(submission);
	return prologue->endRecording() ? prologue : nullptr;
}


template<ECommandListType kType>
FenceValue D3D12CommandQueue<kType>::executeLocked(D3D12CommandBatch& batch)
{
	const FenceValue signal_value = fence_->signalOnGpu(command_queue_.Get(), batch.nativeLists());
	// Execute may already have reached the GPU. Keep the lists owned until shutdown if Signal failed.
	if (signal_value == kInvalidFenceValue) return signal_value;
	batch.commit({ kType, signal_value });
	batch.recordSubmission(signal_value);
	command_list_pool_->retire(batch.lists(), signal_value);
	batch.reset();
	return signal_value;
}


template<ECommandListType kType>
FenceValue D3D12CommandQueue<kType>::executePrologue(D3D12RenderDevice& device,
	const D3D12ResourceStateTracker::Submission& submission, const D3D12ResourceStateTracker::Dependencies& waits)
{
	const std::lock_guard lock(submission_mutex_);
	if (!device.waitDependencies(kType, waits)) return kInvalidFenceValue;
	// Do not flush unrelated pending graphics lists to prepare a Compute or Copy resource.
	D3D12CommandBatch bridge;
	auto* prologue = recordPrologue(submission);
	if (!prologue) return kInvalidFenceValue;
	bridge.append(*prologue);
	return executeLocked(bridge);
}


template<ECommandListType kType>
FenceValue D3D12CommandQueue<kType>::executePendingCommandLists(D3D12RenderDevice& device)
{
	const std::lock_guard lock(submission_mutex_);
	if (pending_failed_) return kInvalidFenceValue;
	if (pending_.empty()) return device.hasSubmissionFailure() ? kInvalidFenceValue : 0;

	D3D12ResourceStateTracker::Dependencies waits{};
	const auto submission = pending_.prepare(waits, kType);
	if (!submission.empty())
	{
		if constexpr (kType == ECommandListType::kDirect)
		{
			auto* prologue = recordPrologue(submission);
			if (!prologue) return kInvalidFenceValue;
			pending_.prepend(*prologue);
		}
		else
		{
			// Direct can initialize placed targets and transition graphics-only states.
			const auto ready = device.prepareResources(submission, waits);
			if (ready == kInvalidFenceValue) return ready;
			waits = {};
			waits[static_cast<size_t>(ECommandListType::kDirect)] = ready;
		}
	}
	if (!device.waitDependencies(kType, waits)) return kInvalidFenceValue;
	return executeLocked(pending_);
}


template<ECommandListType kType>
FenceValue D3D12CommandQueue<kType>::join(const D3D12Fence& producer, FenceValue value)
{
	const std::lock_guard<std::mutex> lock(submission_mutex_);
	if (!producer.waitValueOnGpu(value, command_queue_.Get())) return kInvalidFenceValue;
	return fence_->signalOnGpu(command_queue_.Get());
}


template<ECommandListType kType>
D3D12_RESOURCE_STATES D3D12CommandQueue<kType>::pendingState(ID3D12Resource* resource, D3D12_RESOURCE_STATES fallback)
{
	const std::lock_guard<std::mutex> lock(submission_mutex_);
	return pending_.pendingState(resource, fallback);
}


template<ECommandListType kType>
bool D3D12CommandQueue<kType>::addPendingCommandList(ICommandList& command_list)
{
	const std::lock_guard<std::mutex> lock(submission_mutex_);
	D3D12CommandList& d3d12_command_list = static_cast<D3D12CommandList&>(command_list);
	if (pending_failed_) return false;
	const auto submission = pending_.publish(d3d12_command_list);
	if (!submission.empty())
	{
		auto* prologue = recordPrologue(submission);
		if (!prologue)
		{
			// Block a concurrent execute before releasing the lock on this partially published batch.
			pending_failed_ = true;
			return false;
		}
		pending_.append(*prologue);
	}
	pending_.append(d3d12_command_list);
	return true;
}


template<ECommandListType kType>
bool D3D12CommandQueue<kType>::waitValue(FenceValue value)
{
	if (value == 0) return true;
	if (value >= fence_->getNextSignalValue()) return false;

	// Other threads can continue submitting while the CPU waits.
	if (!fence_->waitValueOnCpu(value)) return false;
	const std::lock_guard<std::mutex> lock(submission_mutex_);
	collectCompletedLocked();
	return true;
}


template<ECommandListType kType>
FenceValue D3D12CommandQueue<kType>::signal()
{
	const std::lock_guard<std::mutex> lock(submission_mutex_);
	return fence_->signalOnGpu(command_queue_.Get());
}


template<ECommandListType kType>
bool D3D12CommandQueue<kType>::waitGpuIdle()
{
	return waitValue(signal());
}


template<ECommandListType kType>
FenceValue D3D12CommandQueue<kType>::completedFence() const
{
	return fence_->getCompletedValue();
}


template<ECommandListType kType>
void D3D12CommandQueue<kType>::collectCompletedLocked()
{
	const FenceValue completed = completedFence();
	if (completed == kInvalidFenceValue) return;
#ifdef BOREAL_PROFILING
	updateGpuCalibration();
	command_list_pool_->collectCompleted(completed, gpu_queue_timing_);
#else
	command_list_pool_->collectCompleted(completed, {});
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
#endif


template<ECommandListType kType>
void D3D12CommandQueue<kType>::collectCompleted()
{
	const std::lock_guard<std::mutex> lock(submission_mutex_);
	collectCompletedLocked();
}


template<ECommandListType kType>
D3D12CommandQueue<kType>::~D3D12CommandQueue()
{
	// The device drains all queues and joins the submission worker before releasing them.
#ifdef BOREAL_PROFILING
	if (profiler_)
	{
		profiler_->releaseGpuQueue(gpu_queue_timing_.id);
	}
#endif
}


template<ECommandListType kType>
D3D12CommandQueue<kType>::D3D12CommandQueue(
	Microsoft::WRL::ComPtr<ID3D12CommandQueue>&& command_queue,
	std::unique_ptr<D3D12Fence>&& fence,
	std::unique_ptr<D3D12CommandListPool<kType>>&& command_list_pool_)
	: command_queue_(std::move(command_queue))
	, fence_(std::move(fence))
	, command_list_pool_(std::move(command_list_pool_))
{}


#ifdef BOREAL_PROFILING
template<ECommandListType kType>
void D3D12CommandQueue<kType>::updateGpuCalibration()
{
	const uint64_t capture_id = profiler_ ? profiler_->getCaptureId() : 0;
	if (!capture_id && !core::GpuTimingFrameScope::getCurrent() && !core::Profiler::isLocalTimingEnabled()) return;
	if (!gpu_queue_timing_.cpu_frequency)
	{
		LARGE_INTEGER frequency{};
		if (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0) return;
		gpu_queue_timing_.cpu_frequency = static_cast<uint64_t>(frequency.QuadPart);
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
		gpu_queue_timing_.calibration = { capture_id, gpu_ticks, cpu_ticks, capture_id ? profiler_->getCpuTimestamp() : 0 };
	}
	next_gpu_calibration_ms_ = now_ms + kGpuCalibrationIntervalMs;
}
#endif


template<ECommandListType kType>
void D3D12CommandQueue<kType>::setGpuDebugName()
{
	SET_D3D12_RESOURCE_DEBUG_NAME(command_queue_.Get(), "D3D12CommandQueue<%s>::command_queue_",
		kCommandListTypeNamesMapping[static_cast<size_t>(kType)].value);
}


template class D3D12CommandQueue<ECommandListType::kDirect>;
template class D3D12CommandQueue<ECommandListType::kCompute>;
template class D3D12CommandQueue<ECommandListType::kCopy>;

}  // namespace render
