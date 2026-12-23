#pragma once

#include "d3d12common.hpp"

#include <atomic>
#include <memory>


namespace D3D12MA {
class Allocation;
class Allocator;
}


namespace render {

// Shared with pending batches, including uploads that outlive their render device wrappers.
// Recorders only read state. The device serializes last_use and state publication.
struct D3D12ResourceTimeline
{
	std::atomic<D3D12_RESOURCE_STATES> state{ D3D12_RESOURCE_STATE_COMMON };
	QueueFence last_use{};
};


// Retain both the native object and its heap range until the last GPU user retires.
class D3D12Resource
{
	friend class D3D12RenderDevice;

public:
	D3D12Resource();
	explicit D3D12Resource(ID3D12Resource2* back_buffer);
	D3D12Resource(const D3D12Resource&);
	D3D12Resource(D3D12Resource&&) noexcept;
	~D3D12Resource();

	D3D12Resource& operator=(const D3D12Resource&) = delete;
	D3D12Resource& operator=(D3D12Resource&&) = delete;

	uint64_t getAllocationSize() const;
	ID3D12Resource2* get() const { return resource_.Get(); }
	ID3D12Resource2* operator->() const { return get(); }

private:
	// Release the extra resource reference before D3D12MA can reuse its placement.
	Microsoft::WRL::ComPtr<D3D12MA::Allocation> allocation_;
	Microsoft::WRL::ComPtr<ID3D12Resource2> resource_;
};

}  // namespace render
