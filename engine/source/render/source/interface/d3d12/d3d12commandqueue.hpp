#pragma once

#include "interface/common.h"
#include "d3d12commandlistpool.hpp"
#include "d3d12common.hpp"
#include "d3d12commandbatch.hpp"

#include <engine/core/utility/gputiming.h>

#include <memory>
#include <mutex>


namespace core {
class IProfiler;
}  // namespace core

namespace render {
class ICommandList;
class IRenderDevice;
class D3D12Fence;
}  // namespace render


namespace render {

template <ECommandListType kType>
class D3D12CommandQueue final : public internal::RenderObject
{
public:
	static std::unique_ptr<D3D12CommandQueue<kType>> create(IRenderDevice& render_device);

	[[nodiscard]] D3D12CommandList* acquireCommandList(const std::string& name);
	FenceValue executePendingCommandLists(D3D12RenderDevice& device);
	FenceValue executePrologue(D3D12RenderDevice& device, const D3D12ResourceStateTracker::Submission& submission,
		const D3D12ResourceStateTracker::Dependencies& waits);
	FenceValue signal();
	FenceValue join(const D3D12Fence& producer, FenceValue value);
	const D3D12Fence& fence() const { return *fence_; }
	[[nodiscard]] bool addPendingCommandList(ICommandList& command_list);

	bool waitValue(FenceValue value);
	bool waitGpuIdle();
#ifdef BOREAL_PROFILING
	// Set before recording commands. The profiler must outlive the queue.
	void setProfiler(core::IProfiler* profiler);
#endif
	void collectCompleted();

	FenceValue completedFence() const;
	ID3D12CommandQueue* getD3D12CommandQueue() const { return command_queue_.Get(); }

	~D3D12CommandQueue();

private:
	friend class D3D12RenderDevice;
	D3D12_RESOURCE_STATES pendingState(ID3D12Resource* resource, D3D12_RESOURCE_STATES fallback);
	[[nodiscard]] D3D12CommandList* recordPrologue(const D3D12ResourceStateTracker::Submission& submission);
	FenceValue executeLocked(D3D12CommandBatch& batch);

	D3D12CommandQueue(
		Microsoft::WRL::ComPtr<ID3D12CommandQueue>&& command_queue,
		std::unique_ptr<D3D12Fence>&& fence,
		std::unique_ptr<D3D12CommandListPool<kType>>&& command_list_pool_);

#ifdef BOREAL_PROFILING
	void updateGpuCalibration();
#endif
	void collectCompletedLocked();
	[[nodiscard]] D3D12CommandList* acquireLocked(const std::string& name);
	void setGpuDebugName() override;

private:
	Microsoft::WRL::ComPtr<ID3D12CommandQueue> command_queue_;
	std::unique_ptr<D3D12Fence> fence_;

	std::unique_ptr<D3D12CommandListPool<kType>> command_list_pool_;
#ifdef BOREAL_PROFILING
	core::IProfiler* profiler_ = nullptr;
	core::GpuQueueTiming gpu_queue_timing_{};
	uint64_t next_gpu_calibration_ms_ = 0;
#endif

	std::mutex submission_mutex_;
	D3D12CommandBatch pending_;
	bool pending_failed_ = false;
};

}  // namespace render
