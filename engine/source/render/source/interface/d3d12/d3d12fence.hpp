#pragma once

#include "interface/fence.hpp"

#include <memory>
#include <mutex>
#include <span>


struct ID3D12CommandList;
struct ID3D12Fence;
struct ID3D12CommandQueue;

typedef void* HANDLE;


namespace render {

class D3D12SubmissionThread;

class D3D12Fence : public IFence
{
public:
	static std::unique_ptr<D3D12Fence> create(IRenderDevice& render_device, D3D12SubmissionThread* submissions = nullptr);

	FenceValue getCompletedValue() const override;

	FenceValue signalOnCpu() override;
	FenceValue signalOnGpu(ID3D12CommandQueue* command_queue, std::span<ID3D12CommandList* const> lists = {});

	bool waitValueOnCpu(FenceValue value) override;
	bool waitValueOnGpu(FenceValue value, ID3D12CommandQueue* command_queue) const;

	~D3D12Fence() override;

private:
	D3D12Fence(ID3D12Fence* fence, HANDLE event_handle, D3D12SubmissionThread* submissions);

	void setGpuDebugName() override;

private:
	ID3D12Fence* fence_;
	HANDLE event_handle_;
	D3D12SubmissionThread* submissions_;
	std::mutex signal_mutex_;
	std::mutex wait_mutex_;
};

}  // namespace render
