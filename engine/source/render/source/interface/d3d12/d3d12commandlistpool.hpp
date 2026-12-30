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

	[[nodiscard]] D3D12CommandList* acquire(const std::string& name);
	void retire(std::span<const std::reference_wrapper<D3D12CommandList>> lists, FenceValue fence);
	void collectCompleted(FenceValue completed, const core::GpuQueueTiming& timing);

	~D3D12CommandListPool() = default;

private:
	explicit D3D12CommandListPool(IRenderDevice& render_device);

private:
	struct RetiredList
	{
		D3D12CommandList& list;
		FenceValue fence;
	};

	IRenderDevice& render_device_;
	std::vector<std::unique_ptr<D3D12CommandList>> command_lists_;
	std::deque<RetiredList> retired_;
	// The first ready_count_ entries have already been collected in submission order.
	size_t ready_count_ = 0;
};

}  // namespace render
