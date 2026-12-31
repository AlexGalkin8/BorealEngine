#pragma once

#include "d3d12resource.hpp"

#include "interface/buffer.h"
#include "d3d12descriptorheap.hpp"

#include <cstddef>
#include <memory>


namespace render {


class D3D12RenderDevice;
class D3D12DxrBlasLayout;


class D3D12Buffer final : public IBuffer
{
public:
	static std::unique_ptr<D3D12Buffer> create(D3D12RenderDevice& render_device, const IBuffer::Desc& desc);

	// An UPLOAD buffer is published only after its mapping succeeds.
	std::byte* uploadAddress() const { return upload_address_; }
	void upload(const void* data, size_t size, size_t offset = 0) override;
	bool read(void* data, size_t size) const override;

	ID3D12Resource2* getResource() { return resource_.get(); }
	ID3D12Resource2* getResource() const { return resource_.get(); }

	uint64_t getAllocationSize() const { return resource_.getAllocationSize(); }

	D3D12DxrBlasLayout* getBlasLayout() { return blas_layout_.get(); }

	bool hasSrv() const { return srv_descriptor_.isValid(); }
	bool hasCbv() const { return cbv_descriptor_.isValid(); }
	bool hasUav() const { return uav_descriptor_.isValid(); }

	D3D12_CPU_DESCRIPTOR_HANDLE getSrvHandle() const;
	D3D12_CPU_DESCRIPTOR_HANDLE getCbvHandle() const;
	D3D12_CPU_DESCRIPTOR_HANDLE getUavHandle() const;

	~D3D12Buffer() override;

private:
	friend class D3D12CommandList;
	friend class D3D12ResourceStateTracker;
	D3D12Buffer(
		const Desc& desc,
		D3D12Resource&& resource,
		D3D12OwnedDescriptor&& srv_descriptor,
		D3D12OwnedDescriptor&& cbv_descriptor,
		D3D12OwnedDescriptor&& uav_descriptor);

	void setGpuDebugName() override;

private:
	std::shared_ptr<D3D12ResourceTimeline> timeline_ = std::make_shared<D3D12ResourceTimeline>();
	D3D12Resource resource_;
	std::unique_ptr<D3D12DxrBlasLayout> blas_layout_;
	std::byte* upload_address_ = nullptr;
	D3D12OwnedDescriptor srv_descriptor_;
	D3D12OwnedDescriptor cbv_descriptor_;
	D3D12OwnedDescriptor uav_descriptor_;
};


inline D3D12_GPU_VIRTUAL_ADDRESS getBufferGpuAddress(const IBuffer& buffer)
{
	return static_cast<const D3D12Buffer&>(buffer).getResource()->GetGPUVirtualAddress();
}

}  // namespace render
