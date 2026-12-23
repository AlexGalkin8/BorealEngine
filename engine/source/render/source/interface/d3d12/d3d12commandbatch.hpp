#pragma once

#include "d3d12resourcestatetracker.hpp"

#include <functional>
#include <span>
#include <unordered_map>
#include <vector>


namespace render {

class D3D12CommandList;


// One ExecuteCommandLists call. Access is serialized by the owning queue.
class D3D12CommandBatch
{
public:
	bool empty() const { return lists_.empty(); }
	std::span<const std::reference_wrapper<D3D12CommandList>> lists() const { return lists_; }
	D3D12_RESOURCE_STATES pendingState(ID3D12Resource* resource, D3D12_RESOURCE_STATES fallback) const;
	D3D12ResourceStateTracker::Submission prepare(D3D12ResourceStateTracker::Dependencies& waits, ECommandListType type) const;
	void commit(QueueFence fence);
	void prepend(D3D12CommandList& list);
	D3D12ResourceStateTracker::Submission publish(D3D12CommandList& list);
	void append(D3D12CommandList& list);
	std::span<ID3D12CommandList* const> nativeLists() const { return native_lists_; }
	void recordSubmission(FenceValue fence);
	void reset();

private:
	std::vector<std::reference_wrapper<D3D12CommandList>> lists_;
	std::vector<ID3D12CommandList*> native_lists_;
	D3D12ResourceStateTracker::BatchStates states_;
};

}  // namespace render
