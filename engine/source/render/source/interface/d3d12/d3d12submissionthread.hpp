#pragma once

#include "interface/common.h"

#include <array>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <span>
#include <thread>
#include <vector>


struct ID3D12CommandList;
struct ID3D12CommandQueue;
struct ID3D12Fence;


namespace render {

// One FIFO preserves the order of cross-queue dependencies. Device queues own
// their fences and retain command lists in their pools through GPU completion.
class D3D12SubmissionThread final
{
public:
	D3D12SubmissionThread();
	~D3D12SubmissionThread();
	D3D12SubmissionThread(const D3D12SubmissionThread&) = delete;
	D3D12SubmissionThread& operator=(const D3D12SubmissionThread&) = delete;

	bool submit(ID3D12CommandQueue* queue, ID3D12Fence* fence, FenceValue signal, std::span<ID3D12CommandList* const> lists);
	bool wait(ID3D12CommandQueue* queue, ID3D12Fence* fence, FenceValue value);
	// Wait for driver calls through the current ticket. GPU execution may continue.
	bool flush();
	bool hasFailed() const { return failed_.load(); }

private:
	struct Packet
	{
		ID3D12CommandQueue* queue;
		ID3D12Fence* fence;
		FenceValue value;
		bool wait;
		std::vector<ID3D12CommandList*> lists;

		bool execute() const;
	};

	bool enqueue(ID3D12CommandQueue* queue, ID3D12Fence* fence, FenceValue value, bool wait,
		std::span<ID3D12CommandList* const> lists);
	void run();

	std::mutex mutex_;
	std::condition_variable ready_;
	std::condition_variable progress_;
	std::array<Packet, 64> packets_{};
	uint64_t submitted_ = 0;
	uint64_t completed_ = 0;
	std::atomic<bool> failed_ = false;
	bool stopping_ = false;
	std::thread worker_;
};

}  // namespace render
