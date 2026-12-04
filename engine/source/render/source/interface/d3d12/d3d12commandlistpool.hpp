#pragma once

#include "interface/common.h"

#include <memory>
#include <string>
#include <vector>
#include <deque>
#include <span>
#include <functional>


namespace core {
struct GpuQueueTiming;
}  // namespace core

namespace render {
class IRenderDevice;
class D3D12CommandList;
}  // namespace render


namespace render {

template <ECommandListType kType>
class D3D12CommandListPool final : public utility::NonCopyable
{
public:
	static std::unique_ptr<D3D12CommandListPool> create(IRenderDevice& render_device)
	{
		return std::unique_ptr<D3D12CommandListPool>(new D3D12CommandListPool(render_device));
	}

	D3D12CommandList& acquire(const std::string& name, FenceValue completed_value);
	void release(std::span<const std::reference_wrapper<D3D12CommandList>> command_lists, FenceValue fence_value);
#ifdef BOREAL_PROFILING
	void collectCompletedGpuTimings(FenceValue completed_value, const core::GpuQueueTiming& queue_timing);
#endif

	~D3D12CommandListPool() = default;

private:
	explicit D3D12CommandListPool(IRenderDevice& render_device);

private:
	IRenderDevice& render_device_;
	std::vector<std::unique_ptr<D3D12CommandList>> command_lists_;
	std::deque<std::reference_wrapper<D3D12CommandList>> executing_command_lists_;
#ifdef BOREAL_PROFILING
	size_t collected_timing_count_ = 0;
#endif
};



}  // namespace render
