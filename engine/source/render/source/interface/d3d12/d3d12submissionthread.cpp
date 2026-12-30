#include "d3d12submissionthread.hpp"
#include "d3d12common.hpp"

#include <engine/core/utility/log.h>
#include <engine/core/utility/profiler.h>


namespace render {

D3D12SubmissionThread::D3D12SubmissionThread()
	: worker_([this] { run(); })
{}


D3D12SubmissionThread::~D3D12SubmissionThread()
{
	{
		const std::lock_guard lock(mutex_);
		stopping_ = true;
	}
	ready_.notify_one();
	worker_.join();
}


bool D3D12SubmissionThread::submit(ID3D12CommandQueue* queue, ID3D12Fence* fence, FenceValue signal,
	std::span<ID3D12CommandList* const> lists)
{
	return enqueue(queue, fence, signal, false, lists);
}


bool D3D12SubmissionThread::wait(ID3D12CommandQueue* queue, ID3D12Fence* fence, FenceValue value)
{
	return enqueue(queue, fence, value, true, {});
}


bool D3D12SubmissionThread::enqueue(ID3D12CommandQueue* queue, ID3D12Fence* fence, FenceValue value, bool wait,
	std::span<ID3D12CommandList* const> lists)
{
	std::unique_lock lock(mutex_);
	progress_.wait(lock, [this] { return failed_ || submitted_ - completed_ < packets_.size(); });
	if (failed_) return false;
	auto& packet = packets_[submitted_ % packets_.size()];
	packet.queue = queue;
	packet.fence = fence;
	packet.value = value;
	packet.wait = wait;
	packet.lists.assign(lists.begin(), lists.end());
	++submitted_;
	lock.unlock();
	ready_.notify_one();
	return true;
}


bool D3D12SubmissionThread::flush()
{
	std::unique_lock lock(mutex_);
	const auto target = submitted_;
	progress_.wait(lock, [&] { return failed_ || completed_ >= target; });
	return !failed_;
}


bool D3D12SubmissionThread::Packet::execute() const
{
	if (!wait && !lists.empty()) queue->ExecuteCommandLists(static_cast<UINT>(lists.size()), lists.data());
	const HRESULT result = wait ? queue->Wait(fence, value) : queue->Signal(fence, value);
	if (FAILED(result))
	{
		LOG_ERROR("D3D12", "Submission thread failed in {} at fence {} (HRESULT 0x{:08X}).",
			wait ? "Wait" : "Signal", value, static_cast<uint32_t>(result));
	}
	return SUCCEEDED(result);
}


void D3D12SubmissionThread::run()
{
	SetThreadDescription(GetCurrentThread(), L"GPU Submission Thread");
#ifdef BOREAL_PROFILING
	core::CpuTimeline::setThreadName("GPU Submission Thread");
#endif
	for (;;)
	{
		std::unique_lock lock(mutex_);
		ready_.wait(lock, [this] { return stopping_ || submitted_ != completed_; });
		if (submitted_ == completed_) return;
		// Keep the slot occupied while the driver consumes its pointer array.
		const auto& packet = packets_[completed_ % packets_.size()];
		lock.unlock();
		bool success;
		{
			PROFILE_CPU("GPU submission");
			success = packet.execute();
		}
		lock.lock();
		failed_ = !success;
		++completed_;
		lock.unlock();
		progress_.notify_all();
		if (!success) return;
	}
}

}  // namespace render
