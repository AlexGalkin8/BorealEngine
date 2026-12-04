#include "d3d12commandlistpool.hpp"
#include "d3d12commandlist.hpp"

#include "interface/fence.hpp"

namespace render {

template<ECommandListType kType>
D3D12CommandList& D3D12CommandListPool<kType>::acquire(const std::string& name, FenceValue completed_value)
{
	if (!executing_command_lists_.empty() && completed_value != kInvalidFenceValue &&
		executing_command_lists_.front().get().fence_value_ <= completed_value)
	{
		D3D12CommandList& command_list = executing_command_lists_.front().get();
#ifdef BOREAL_PROFILING
		// Acquisition and collection use the same completed fence value.
		ASSERT_MSG(collected_timing_count_ > 0, "Collect GPU timings before reusing completed command lists");
		--collected_timing_count_;
#endif
		executing_command_lists_.pop_front();
		command_list.setName(name);
		return command_list;
	}

	std::unique_ptr<D3D12CommandList> new_list = D3D12CommandList::create(render_device_, kType);
	ASSERT_MSG(new_list, "Failed to create D3D12CommandList");

	new_list->setName(name);
	command_lists_.push_back(std::move(new_list));

	return *command_lists_.back();
}


template<ECommandListType kType>
void D3D12CommandListPool<kType>::release(std::span<const std::reference_wrapper<D3D12CommandList>> command_lists, FenceValue fence_value)
{
	for (const std::reference_wrapper<D3D12CommandList>& command_list_ref : command_lists)
	{
		D3D12CommandList& command_list = command_list_ref.get();
		command_list.fence_value_ = fence_value;
		executing_command_lists_.push_back(command_list);
	}
}


#ifdef BOREAL_PROFILING
template<ECommandListType kType>
void D3D12CommandListPool<kType>::collectCompletedGpuTimings(FenceValue completed_value, const core::GpuQueueTiming& queue_timing)
{
	if (completed_value == kInvalidFenceValue)
	{
		return;
	}
	while (collected_timing_count_ < executing_command_lists_.size())
	{
		D3D12CommandList& completed = executing_command_lists_[collected_timing_count_].get();
		if (completed.fence_value_ > completed_value)
		{
			break;
		}
		completed.collectTimestamps(queue_timing);
		++collected_timing_count_;
	}
}
#endif


template<ECommandListType kType>
D3D12CommandListPool<kType>::D3D12CommandListPool(IRenderDevice& render_device)
	: render_device_(render_device)
{
}

template class D3D12CommandListPool<ECommandListType::kDirect>;
template class D3D12CommandListPool<ECommandListType::kCompute>;
template class D3D12CommandListPool<ECommandListType::kCopy>;

}  // namespace render
