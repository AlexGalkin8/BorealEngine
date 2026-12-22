#pragma once

#include "d3d12resource.hpp"

#include "interface/texture.h"
#include "d3d12descriptorheap.hpp"

#include <atomic>
#include <memory>
#include <vector>


struct ID3D12Resource2;


namespace render {

class D3D12RenderDevice;
class D3D12SwapChain;


class D3D12Texture final : public ITexture
{
	friend class D3D12ResourceStateTracker;

public:
	static std::unique_ptr<D3D12Texture> create(D3D12RenderDevice& render_device, const ITexture::Desc& desc);
	static std::unique_ptr<D3D12Texture> createBackBuffer(D3D12RenderDevice& render_device, const ITexture::Desc& desc, ID3D12Resource2* resource);

	ID3D12Resource2* getResource() const { return resource_.get(); }

	D3D12_CPU_DESCRIPTOR_HANDLE getSrvHandle() const;
	D3D12_CPU_DESCRIPTOR_HANDLE getUavHandle(uint32_t mip_level = 0) const;
	D3D12_CPU_DESCRIPTOR_HANDLE getRtvHandle(uint32_t array_slice = 0) const;
	D3D12_CPU_DESCRIPTOR_HANDLE getDsvHandle(uint32_t array_slice = 0) const;

	bool hasSrv() const { return srv_descriptor_.isValid(); }
	bool hasUav(uint32_t mip_level = 0) const { return mip_level < uav_descriptors_.size() && uav_descriptors_[mip_level].isValid(); }
	bool hasRtv(uint32_t array_slice = 0) const { return array_slice < rtv_descriptors_.size() && rtv_descriptors_[array_slice].isValid(); }
	bool hasDsv(uint32_t array_slice = 0) const { return array_slice < dsv_descriptors_.size() && dsv_descriptors_[array_slice].isValid(); }

	~D3D12Texture() override;
	void uploadPixels(const void* data, uint32_t size, ICommandList* upload_commands) override;

private:
	D3D12Texture(
		const Desc& desc,
		D3D12Resource&& resource,
		D3D12OwnedDescriptor&& srv_descriptor = {},
		std::vector<D3D12OwnedDescriptor>&& rtv_descriptors = {},
		std::vector<D3D12OwnedDescriptor>&& dsv_descriptors = {},
		std::vector<D3D12OwnedDescriptor>&& uav_descriptors = {});

	void setGpuDebugName() override;

private:
	// State at the tail of the submitted direct queue, including pending lists.
	mutable std::atomic_bool needs_initialization_ = false;
	mutable std::atomic<D3D12_RESOURCE_STATES> direct_state_{ D3D12_RESOURCE_STATE_PRESENT };
	D3D12Resource resource_;
	D3D12RenderDevice* render_device_ = nullptr;
	bool uploaded_ = false;
	D3D12OwnedDescriptor srv_descriptor_;
	std::vector<D3D12OwnedDescriptor> rtv_descriptors_;
	std::vector<D3D12OwnedDescriptor> dsv_descriptors_;
	std::vector<D3D12OwnedDescriptor> uav_descriptors_;
};

}  // namespace render
