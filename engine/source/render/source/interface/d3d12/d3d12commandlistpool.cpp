#include "d3d12commandlistpool.hpp"
#include "d3d12commandlist.hpp"
#include "d3d12renderdevice.hpp"

#include "interface/fence.hpp"

namespace render {

template<ECommandListType kType>
D3D12CommandList* D3D12CommandListPool<kType>::acquire(const std::string& name)
{
	if (ready_count_ != 0)
	{
		D3D12CommandList& list = retired_.front().list;
		retired_.pop_front();
		--ready_count_;
		list.setName(name);
		return &list;
	}

	std::unique_ptr<D3D12CommandList> new_list = D3D12CommandList::create(render_device_, kType);
	if (!new_list) return nullptr;

	new_list->setName(name);
	command_lists_.push_back(std::move(new_list));

	return command_lists_.back().get();
}


template<ECommandListType kType>
void D3D12CommandListPool<kType>::retire(std::span<const std::reference_wrapper<D3D12CommandList>> lists, FenceValue fence)
{
	for (D3D12CommandList& list : lists)
	{
		retired_.push_back({ list, fence });
	}
}


template<ECommandListType kType>
void D3D12CommandListPool<kType>::collectCompleted(FenceValue completed, [[maybe_unused]] const core::GpuQueueTiming& timing)
{
	if (completed == kInvalidFenceValue || ready_count_ == retired_.size() || retired_[ready_count_].fence > completed)
	{
		return;
	}

	if constexpr (kType != ECommandListType::kCopy)
	{
		static_cast<D3D12RenderDevice&>(render_device_).getCbvSrvUavDescriptorHeap()->reclaim(kType, completed);
	}
	while (ready_count_ < retired_.size() && retired_[ready_count_].fence <= completed)
	{
		D3D12CommandList& list = retired_[ready_count_].list;
#ifdef BOREAL_PROFILING
		list.collectTimestamps(timing);
#endif
		if constexpr (kType == ECommandListType::kCopy)
		{
			list.upload_allocator_.releasePages();
		}
		else
		{
			// A list used for a large BLAS or scene upload can sit idle in the pool indefinitely.
			list.upload_allocator_.reset();
		}
		list.upload_resources_.clear();
		++ready_count_;
	}
}


template<ECommandListType kType>
D3D12CommandListPool<kType>::D3D12CommandListPool(IRenderDevice& render_device)
	: render_device_(render_device)
{
}

template class D3D12CommandListPool<ECommandListType::kDirect>;
template class D3D12CommandListPool<ECommandListType::kCompute>;
template class D3D12CommandListPool<ECommandListType::kCopy>;

}  // namespace render
