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
	D3D12_RESOURCE_STATES pendingBufferState(ID3D12Resource* resource) const;
	D3D12ResourceStateTracker::Submission publish(D3D12CommandList& list);
	void append(D3D12CommandList& list);
	void execute(ID3D12CommandQueue& queue) const;
	void recordSubmission(FenceValue fence);
	void reset();

private:
	std::vector<std::reference_wrapper<D3D12CommandList>> lists_;
	std::vector<ID3D12CommandList*> native_lists_;
	std::unordered_map<ID3D12Resource*, D3D12_RESOURCE_STATES> buffer_states_;
};

}  // namespace render
