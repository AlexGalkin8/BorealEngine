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

	ICommandList& acquireCommandList(const std::string& name);
	FenceValue executePendingCommandLists();
	void addPendingCommandList(ICommandList& command_list);

	void waitValue(FenceValue value);
	void waitGpuIdle();
#ifdef BOREAL_PROFILING
	// Set before recording commands. The profiler must outlive the queue.
	void setProfiler(core::IProfiler* profiler);
	void collectGpuTimings();
#endif

	FenceValue completedFence() const;
	ID3D12CommandQueue* getD3D12CommandQueue() const { return command_queue_.Get(); }

	~D3D12CommandQueue();

private:
	friend class D3D12RenderDevice;
	D3D12_RESOURCE_STATES pendingBufferState(ID3D12Resource* resource);

	D3D12CommandQueue(
		Microsoft::WRL::ComPtr<ID3D12CommandQueue>&& command_queue,
		std::unique_ptr<D3D12Fence>&& fence,
		std::unique_ptr<D3D12CommandListPool<kType>>&& command_list_pool_);

#ifdef BOREAL_PROFILING
	void updateGpuCalibration();
#endif
	void collectCompletedLocked();
	D3D12CommandList& acquireLocked(const std::string& name);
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
};

}  // namespace render
