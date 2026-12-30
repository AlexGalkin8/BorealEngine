#include "d3d12fence.hpp"
#include "d3d12submissionthread.hpp"
#include "d3d12common.hpp"
#include "d3d12renderdevice.hpp"
#include "debug/modeluploadtimings.hpp"

namespace render {

std::unique_ptr<D3D12Fence> D3D12Fence::create(IRenderDevice& render_device, D3D12SubmissionThread* submissions)
{
	D3D12RenderDevice& d3d12_render_interface = static_cast<D3D12RenderDevice&>(render_device);

	Microsoft::WRL::ComPtr<ID3D12Fence> fence;
	D3D12_ASSERT_RETURN_NULL(d3d12_render_interface.getD3D12Device()->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));

	HANDLE event_handle = CreateEventW(nullptr, FALSE, FALSE, nullptr);
	if (!event_handle)
	{
		const DWORD error = GetLastError();
		D3D12_ASSERT_RETURN_NULL(error ? HRESULT_FROM_WIN32(error) : E_FAIL, "CreateEventW");
	}

	return std::unique_ptr<D3D12Fence>(new D3D12Fence(fence.Detach(), event_handle, submissions));
}


FenceValue D3D12Fence::getCompletedValue() const
{
	return fence_->GetCompletedValue();
}


FenceValue D3D12Fence::signalOnCpu()
{
	const std::lock_guard<std::mutex> lock(signal_mutex_);
	D3D12_ASSERT_RETURN(fence_->Signal(getNextSignalValue()), kInvalidFenceValue);
	return next_signal_value_++;
}


FenceValue D3D12Fence::signalOnGpu(ID3D12CommandQueue* command_queue, std::span<ID3D12CommandList* const> lists)
{
	const std::lock_guard lock(signal_mutex_);
	// Publish the value only once the execute and its signal are ordered in the FIFO.
	if (submissions_)
	{
		if (!submissions_->submit(command_queue, fence_, getNextSignalValue(), lists)) return kInvalidFenceValue;
	}
	else
	{
		if (!lists.empty()) command_queue->ExecuteCommandLists(static_cast<UINT>(lists.size()), lists.data());
		D3D12_ASSERT_RETURN(command_queue->Signal(fence_, getNextSignalValue()), kInvalidFenceValue);
	}
	return next_signal_value_++;
}


bool D3D12Fence::waitValueOnCpu(FenceValue value)
{
	if (value >= getNextSignalValue()) return false;
	const std::lock_guard<std::mutex> lock(wait_mutex_);
	if (getCompletedValue() < value)
	{
		if (submissions_ && !submissions_->flush()) return false;
		D3D12_ASSERT_RETURN(fence_->SetEventOnCompletion(value, event_handle_), false);
		const ModelUploadTimer wait_timer(&ModelUploadTimings::fence_wait_ms);
		const DWORD wait = WaitForSingleObject(event_handle_, INFINITE);
		if (wait != WAIT_OBJECT_0)
		{
			const DWORD error = wait == WAIT_FAILED ? GetLastError() : 0;
			D3D12_ASSERT_RETURN(error ? HRESULT_FROM_WIN32(error) : E_FAIL, false, "WaitForSingleObject (GPU fence)");
		}
	}
	const auto completed = getCompletedValue();
	return completed != kInvalidFenceValue && completed >= value;
}


bool D3D12Fence::waitValueOnGpu(FenceValue value, ID3D12CommandQueue* command_queue) const
{
	if (!value || value >= getNextSignalValue()) return false;
	if (submissions_) return submissions_->wait(command_queue, fence_, value);
	D3D12_ASSERT_RETURN(command_queue->Wait(fence_, value), false);
	return true;
}


D3D12Fence::~D3D12Fence()
{
	if (event_handle_ != nullptr)
	{
		CloseHandle(event_handle_);
		event_handle_ = nullptr;
	}

	D3D12_SAFE_RELEASE(fence_);
}


D3D12Fence::D3D12Fence(ID3D12Fence* fence, HANDLE event_handle, D3D12SubmissionThread* submissions)
	: fence_(fence)
	, event_handle_(event_handle)
	, submissions_(submissions)
{
}


void D3D12Fence::setGpuDebugName()
{
	SET_D3D12_RESOURCE_DEBUG_NAME(fence_, getName());
}

}  // namespace render
