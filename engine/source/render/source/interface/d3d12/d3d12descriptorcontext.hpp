#pragma once

#include "d3d12descriptorheap.hpp"
#include "interface/commandlist.h"

#include <map>
#include <span>
#include <vector>


namespace render {

class D3D12CommandList;


// Descriptor tables are immutable for the duration of a command list recording.
class D3D12DescriptorContext
{
public:
	bool empty() const { return ranges_.empty(); }
	D3D12_GPU_DESCRIPTOR_HANDLE getOrCreate(D3D12CommandList& commands, std::span<const DescriptorResource> resources);
	void retire(D3D12ShaderVisibleDescriptorHeap& heap, ECommandListType queue, FenceValue fence);

private:
	struct TableLess
	{
		using is_transparent = void;
		bool operator()(std::span<const DescriptorResource> left, std::span<const DescriptorResource> right) const;
	};

	std::map<std::vector<DescriptorResource>, D3D12_GPU_DESCRIPTOR_HANDLE, TableLess> tables_;
	std::vector<D3D12ShaderVisibleDescriptorHeap::Range> ranges_;
	bool descriptor_exhaustion_logged_ = false;
};

}  // namespace render
