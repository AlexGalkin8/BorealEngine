#include "d3d12texture.hpp"
#include "d3d12buffer.hpp"
#include "d3d12common.hpp"
#include "d3d12commandlist.hpp"
#include "d3d12renderdevice.hpp"
#include "debug/modeluploadtimings.hpp"

#include <cstring>
#include <vector>

#include <engine/core/utility/assert.h>
#include <engine/core/utility/log.h>
#include <engine/core/utility/profiler.h>


namespace render {

namespace {

constexpr uint16_t kCubeFaceCount = 6;


bool createRtvDescriptor(D3D12RenderDevice& render_device, ID3D12Resource2* resource, bool cube, uint32_t array_slice,
	D3D12OwnedDescriptor& out_descriptor)
{
	ASSERT_MSG_RETURN(resource != nullptr, false, "RTV resource is null");

	D3D12DescriptorHeap::Allocation rtv_allocation = render_device.getRtvDescriptorHeap()->allocate();
	ASSERT_MSG_RETURN(rtv_allocation.isValid(), false, "Failed to allocate RTV descriptor");

	D3D12_RENDER_TARGET_VIEW_DESC rtv_desc = {};
	rtv_desc.Format = resource->GetDesc().Format;
	if (cube)
	{
		rtv_desc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DARRAY;
		rtv_desc.Texture2DArray.FirstArraySlice = array_slice;
		rtv_desc.Texture2DArray.ArraySize = 1;
	}
	else
	{
		rtv_desc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
	}

	render_device.getD3D12Device()->CreateRenderTargetView(resource, &rtv_desc, rtv_allocation.cpu);
	out_descriptor.reset(render_device.getRtvDescriptorHeap(), rtv_allocation);
	return true;
}


bool createDsvDescriptor(D3D12RenderDevice& render_device, ID3D12Resource2* resource, DXGI_FORMAT format, bool cube, uint32_t array_slice,
	D3D12OwnedDescriptor& out_descriptor)
{
	ASSERT_MSG_RETURN(resource != nullptr, false, "D3D12Texture: DSV resource is null");

	D3D12DescriptorHeap::Allocation dsv_allocation = render_device.getDsvDescriptorHeap()->allocate();
	ASSERT_MSG_RETURN(dsv_allocation.isValid(), false, "D3D12Texture: failed to allocate DSV descriptor");

	D3D12_DEPTH_STENCIL_VIEW_DESC dsv_desc = {};
	dsv_desc.Format = format;
	dsv_desc.Flags = D3D12_DSV_FLAG_NONE;
	if (cube)
	{
		dsv_desc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DARRAY;
		dsv_desc.Texture2DArray.FirstArraySlice = array_slice;
		dsv_desc.Texture2DArray.ArraySize = 1;
	}
	else
	{
		dsv_desc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
	}
	render_device.getD3D12Device()->CreateDepthStencilView(resource, &dsv_desc, dsv_allocation.cpu);

	out_descriptor.reset(render_device.getDsvDescriptorHeap(), dsv_allocation);
	return true;
}


bool createSrvDescriptor(D3D12RenderDevice& render_device, ID3D12Resource2* resource, const D3D12_RESOURCE_DESC& resource_desc,
	DXGI_FORMAT format, D3D12OwnedDescriptor& out_descriptor, bool cube = false)
{
	ASSERT_MSG_RETURN(resource != nullptr, false, "D3D12Texture: SRV resource is null");

	D3D12DescriptorHeap::Allocation srv_allocation = render_device.getCbvSrvUavCpuDescriptorHeap()->allocate();
	ASSERT_MSG_RETURN(srv_allocation.isValid(), false, "D3D12Texture: failed to allocate persistent SRV descriptor");

	D3D12_SHADER_RESOURCE_VIEW_DESC srv_desc = {};
	srv_desc.Format = format;
	srv_desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	if (cube)
	{
		srv_desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
		srv_desc.TextureCube.MipLevels = resource_desc.MipLevels;
	}
	else if (resource_desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D)
	{
		srv_desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
		srv_desc.Texture3D.MipLevels = resource_desc.MipLevels;
	}
	else
	{
		srv_desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
		srv_desc.Texture2D.MipLevels = resource_desc.MipLevels;
	}
	render_device.getD3D12Device()->CreateShaderResourceView(resource, &srv_desc, srv_allocation.cpu);

	out_descriptor.reset(render_device.getCbvSrvUavCpuDescriptorHeap(), srv_allocation);
	return true;
}

bool createUavDescriptor(D3D12RenderDevice& render_device, ID3D12Resource2& resource, DXGI_FORMAT format, uint32_t mip_level,
	D3D12OwnedDescriptor& descriptor)
{
	D3D12DescriptorHeap* heap = render_device.getCbvSrvUavCpuDescriptorHeap();
	const D3D12DescriptorHeap::Allocation allocation = heap->allocate();
	ASSERT_MSG_RETURN(allocation.isValid(), false, "D3D12Texture: failed to allocate persistent UAV descriptor");

	D3D12_UNORDERED_ACCESS_VIEW_DESC view_desc = {};
	view_desc.Format = format;
	if (resource.GetDesc().Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D)
	{
		view_desc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D;
		view_desc.Texture3D.MipSlice = mip_level;
		view_desc.Texture3D.WSize = UINT32_MAX;
	}
	else
	{
		view_desc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
		view_desc.Texture2D.MipSlice = mip_level;
	}
	render_device.getD3D12Device()->CreateUnorderedAccessView(&resource, nullptr, &view_desc, allocation.cpu);
	descriptor.reset(heap, allocation);
	return true;
}

}  // namespace

std::unique_ptr<D3D12Texture> D3D12Texture::create(D3D12RenderDevice& render_device, const ITexture::Desc& desc)
{
	const bool is_depth_texture = isDepthTextureFormat(desc.format);
	const bool shader_readable_depth = desc.format == ETextureFormat::D32_Float;
	const bool volume = !desc.cube && desc.depth > 1;
	ASSERT_MSG_RETURN_NULL(!volume || (desc.unordered_access && !desc.render_target && !is_depth_texture),
		"3D textures require a shader-writable color format");
	ASSERT_MSG_RETURN_NULL(!isBlockCompressedTextureFormat(desc.format) || (!desc.render_target && !desc.unordered_access),
		"Block-compressed textures require a shader resource");
	ASSERT_MSG_RETURN_NULL(!desc.cube || (desc.width == desc.height && desc.depth == 1 &&
		(!is_depth_texture || shader_readable_depth)), "Invalid cubemap descriptor");

	D3D12_RESOURCE_DESC resource_desc;
	resource_desc.Alignment = 0;
	resource_desc.Width = static_cast<UINT64>(desc.width);
	resource_desc.Height = static_cast<UINT>(desc.height);
	resource_desc.DepthOrArraySize = desc.cube ? kCubeFaceCount : static_cast<UINT16>(desc.depth);
	resource_desc.MipLevels = static_cast<UINT16>(desc.mipCount);
	resource_desc.Format = internal::translateTextureFormatToDxgiFormat(desc.format);
	resource_desc.SampleDesc.Count = 1;
	resource_desc.SampleDesc.Quality = 0;
	resource_desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
	resource_desc.Dimension = volume ? D3D12_RESOURCE_DIMENSION_TEXTURE3D : D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	resource_desc.Flags = D3D12_RESOURCE_FLAG_NONE;

	const DXGI_FORMAT view_format = resource_desc.Format;
	if (shader_readable_depth)
	{
		resource_desc.Format = DXGI_FORMAT_R32_TYPELESS;
	}

	D3D12_RESOURCE_STATES initial_state = D3D12_RESOURCE_STATE_COPY_DEST;
	D3D12_CLEAR_VALUE* clear_value_ptr = nullptr;
	D3D12_CLEAR_VALUE clear_value = {};

	if (is_depth_texture)
	{
		resource_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
		initial_state = D3D12_RESOURCE_STATE_DEPTH_WRITE;

		clear_value.Format = view_format;
		clear_value.DepthStencil.Depth = 1.0f;
		clear_value.DepthStencil.Stencil = 0;
		clear_value_ptr = &clear_value;
	}
	else if (desc.render_target)
	{
		resource_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
		initial_state = D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE;
		clear_value.Format = view_format;
		clear_value_ptr = &clear_value;
	}

	if (desc.unordered_access)
	{
		ASSERT_MSG_RETURN_NULL(!is_depth_texture && !desc.cube && desc.depth > 0 && desc.mipCount > 0,
			"Texture UAV requires a color texture with explicit mip levels");
		D3D12_FEATURE_DATA_FORMAT_SUPPORT support = {};
		support.Format = view_format;
		D3D12_ASSERT_RETURN_NULL(render_device.getD3D12Device()->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support)));
		ASSERT_MSG_RETURN_NULL((support.Support1 & D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW) != 0 &&
			(support.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE) != 0, "Texture format does not support typed UAV stores");
		resource_desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
		initial_state = D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE;
	}

	D3D12Resource resource;
	// The direct queue initializes new targets before exposing their logical entry state.
	const auto creation_state = desc.render_target && !is_depth_texture ? D3D12_RESOURCE_STATE_RENDER_TARGET : initial_state;
	if (!render_device.allocateResource(resource, D3D12_HEAP_TYPE_DEFAULT, resource_desc, creation_state, clear_value_ptr)) return nullptr;

	std::vector<D3D12OwnedDescriptor> rtv_descriptors;
	std::vector<D3D12OwnedDescriptor> dsv_descriptors;
	D3D12OwnedDescriptor srv_descriptor = {};

	if (is_depth_texture)
	{
		const uint32_t dsv_count = desc.cube ? kCubeFaceCount : 1u;
		dsv_descriptors.resize(dsv_count);
		for (uint32_t array_slice = 0; array_slice < dsv_count; ++array_slice)
		{
			ASSERT_MSG_RETURN_NULL(createDsvDescriptor(render_device, resource.get(), view_format, desc.cube, array_slice,
				dsv_descriptors[array_slice]), "Failed to create DSV descriptor for depth texture");
		}
		if (shader_readable_depth)
		{
			ASSERT_MSG_RETURN_NULL(createSrvDescriptor(render_device, resource.get(), resource_desc, DXGI_FORMAT_R32_FLOAT,
				srv_descriptor, desc.cube), "Failed to create depth SRV descriptor");
		}
	}
	else
	{
		if (desc.render_target)
		{
			const uint32_t rtv_count = desc.cube ? kCubeFaceCount : 1u;
			rtv_descriptors.resize(rtv_count);
			for (uint32_t slice = 0; slice < rtv_count; ++slice)
			{
				ASSERT_MSG_RETURN_NULL(createRtvDescriptor(render_device, resource.get(), desc.cube, slice, rtv_descriptors[slice]),
					"Failed to create RTV descriptor for texture");
			}
		}
		ASSERT_MSG_RETURN_NULL(createSrvDescriptor(render_device, resource.get(), resource_desc, view_format, srv_descriptor, desc.cube),
			"Failed to create SRV descriptor for texture");
	}

	std::vector<D3D12OwnedDescriptor> uav_descriptors;
	if (desc.unordered_access)
	{
		uav_descriptors.resize(desc.mipCount);
		for (uint32_t mip_level = 0; mip_level < desc.mipCount; ++mip_level)
		{
			ASSERT_MSG_RETURN_NULL(createUavDescriptor(render_device, *resource.get(), view_format, mip_level, uav_descriptors[mip_level]),
				"Failed to create texture UAV");
		}
	}

	std::unique_ptr<D3D12Texture> texture(new D3D12Texture(
		desc,
		std::move(resource),
		std::move(srv_descriptor),
		std::move(rtv_descriptors),
		std::move(dsv_descriptors),
		std::move(uav_descriptors)));
	texture->timeline_->state = initial_state;
	texture->needs_initialization_ = desc.render_target || is_depth_texture;
	texture->render_device_ = &render_device;
	return texture;
}


std::unique_ptr<D3D12Texture> D3D12Texture::createBackBuffer(D3D12RenderDevice& render_device, const ITexture::Desc& desc, ID3D12Resource2* resource)
{
	ASSERT_MSG_RETURN_NULL(resource != nullptr, "Back buffer resource is null");

	std::vector<D3D12OwnedDescriptor> rtv_descriptors;
	D3D12OwnedDescriptor srv_descriptor = {};

	rtv_descriptors.resize(1);
	ASSERT_MSG_RETURN_NULL(createRtvDescriptor(render_device, resource, false, 0, rtv_descriptors.front()),
		"Failed to create RTV descriptor for texture");
	ASSERT_MSG_RETURN_NULL(createSrvDescriptor(render_device, resource, resource->GetDesc(), resource->GetDesc().Format, srv_descriptor),
		"Failed to create SRV descriptor for texture");

	return std::unique_ptr<D3D12Texture>(new D3D12Texture(desc, D3D12Resource(resource),
		std::move(srv_descriptor), std::move(rtv_descriptors)));
}


D3D12_CPU_DESCRIPTOR_HANDLE D3D12Texture::getSrvHandle() const
{
	return srv_descriptor_.getCpuHandle();
}


D3D12_CPU_DESCRIPTOR_HANDLE D3D12Texture::getUavHandle(uint32_t mip_level) const
{
	ASSERT_MSG_RETURN(hasUav(mip_level), D3D12_CPU_DESCRIPTOR_HANDLE{}, "Texture has no UAV for mip %u", mip_level);
	return uav_descriptors_[mip_level].getCpuHandle();
}


D3D12_CPU_DESCRIPTOR_HANDLE D3D12Texture::getRtvHandle(uint32_t array_slice) const
{
	ASSERT_MSG_RETURN(hasRtv(array_slice), D3D12_CPU_DESCRIPTOR_HANDLE{}, "Render target texture has no RTV for array slice %u", array_slice);
	return rtv_descriptors_[array_slice].getCpuHandle();
}


D3D12_CPU_DESCRIPTOR_HANDLE D3D12Texture::getDsvHandle(uint32_t array_slice) const
{
	ASSERT_MSG_RETURN(hasDsv(array_slice), D3D12_CPU_DESCRIPTOR_HANDLE{}, "Depth texture has no DSV for array slice %u", array_slice);
	return dsv_descriptors_[array_slice].getCpuHandle();
}


D3D12Texture::D3D12Texture(
	const Desc& desc,
	D3D12Resource&& resource,
	D3D12OwnedDescriptor&& srv_descriptor,
	std::vector<D3D12OwnedDescriptor>&& rtv_descriptors,
	std::vector<D3D12OwnedDescriptor>&& dsv_descriptors,
	std::vector<D3D12OwnedDescriptor>&& uav_descriptors)
	: ITexture(desc)
	, resource_(std::move(resource))
	, srv_descriptor_(std::move(srv_descriptor))
	, rtv_descriptors_(std::move(rtv_descriptors))
	, dsv_descriptors_(std::move(dsv_descriptors))
	, uav_descriptors_(std::move(uav_descriptors))
{
#ifndef BOREAL_DEPLOY
	default_heap_bytes_ = resource_.getAllocationSize();
#endif
}


D3D12Texture::~D3D12Texture() = default;


bool D3D12Texture::uploadPixels(const void* data, uint32_t size, ICommandList* upload_commands)
{
	PROFILE_CPU("Upload texture pixels");
	ModelUploadTimer staging_timer(&ModelUploadTimings::texture_staging_ms);
	const bool supported_format = desc_.format == ETextureFormat::kRGBA8_Unorm ||
		desc_.format == ETextureFormat::kRGBA8_Unorm_Srgb || desc_.format == ETextureFormat::kRGBA32_Float ||
		isBlockCompressedTextureFormat(desc_.format);
	ASSERT_MSG_RETURN(render_device_ && !uploaded_ && data &&
		!desc_.render_target && !desc_.unordered_access && supported_format && desc_.depth == 1 && desc_.mipCount > 0, false,
		"Upload requires a new RGBA8, RGBA32_FLOAT or block-compressed texture");
	ID3D12Device9* device = render_device_->getD3D12Device();
	const D3D12_RESOURCE_DESC texture_desc = resource_->GetDesc();
	const uint32_t subresource_count = static_cast<uint32_t>(texture_desc.DepthOrArraySize) * texture_desc.MipLevels;
	std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> footprints;
	std::vector<UINT> row_counts;
	std::vector<UINT64> row_sizes;
	UINT64 upload_size = 0;
	{
		PROFILE_CPU("Calculate texture upload footprints");
		footprints.resize(subresource_count);
		row_counts.resize(subresource_count);
		row_sizes.resize(subresource_count);
		device->GetCopyableFootprints(&texture_desc, 0, subresource_count, 0, footprints.data(),
			row_counts.data(), row_sizes.data(), &upload_size);
		ASSERT_MSG_RETURN(upload_size != UINT64_MAX && upload_size != 0, false, "Invalid texture upload footprint");
		UINT64 packed_size = 0;
		for (uint32_t index = 0; index < subresource_count; ++index)
		{
			packed_size += row_sizes[index] * row_counts[index];
		}
		ASSERT_MSG_RETURN(packed_size == size, false, "Invalid texture upload size");
	}

	auto* list = upload_commands ? upload_commands : render_device_->acquireCommandList(ECommandListType::kDirect, "Texture upload");
	if (!list) return false;
	auto& command_list = static_cast<D3D12CommandList&>(*list);
	UploadAllocation staging = {};
	{
		PROFILE_CPU("Allocate texture staging range");
		staging = command_list.allocateTextureUpload(static_cast<size_t>(upload_size), upload_commands != nullptr);
	}
	if (!staging.isValid())
	{
		// Close the internally acquired list so the queue can recycle it on the next submission.
		if (!upload_commands && !render_device_->submitCommandList(command_list)) return false;
		LOG_ERROR("D3D12Texture", "Failed to allocate {} bytes of texture staging memory.", upload_size);
		return false;
	}
	{
		PROFILE_CPU("Copy mip bytes to texture staging buffer");
		const uint8_t* source_pixels = static_cast<const uint8_t*>(data);
		for (uint32_t index = 0; index < subresource_count; ++index)
		{
			const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& footprint = footprints[index];
			for (uint32_t row = 0; row < row_counts[index]; ++row)
			{
				std::memcpy(staging.data + footprint.Offset +
					static_cast<size_t>(row) * footprint.Footprint.RowPitch, source_pixels, static_cast<size_t>(row_sizes[index]));
				source_pixels += row_sizes[index];
			}
		}
	}
	staging_timer.finish();

	ModelUploadTimer submit_timer(&ModelUploadTimings::texture_submit_ms);
	{
		PROFILE_CPU("Record texture copy commands");
		ID3D12GraphicsCommandList* commands = command_list.getD3D12CommandList();
		command_list.retainUploadResource(resource_);
		D3D12_TEXTURE_COPY_LOCATION source = {};
		source.pResource = static_cast<const D3D12Buffer&>(*staging.buffer).getResource();
		source.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
		D3D12_TEXTURE_COPY_LOCATION destination = {};
		destination.pResource = resource_.get();
		destination.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
		for (uint32_t index = 0; index < subresource_count; ++index)
		{
			source.PlacedFootprint = footprints[index];
			// CPU writes are relative to the allocation, while the copy uses buffer-relative offsets.
			source.PlacedFootprint.Offset += staging.offset;
			destination.SubresourceIndex = index;
			commands->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
		}
		command_list.transitionTexture(*this, EResourceState::kCopyDest, EResourceState::kShaderResource);
	}
	// The list retains the allocation even if the caller discards the texture after a failed wait.
	uploaded_ = true;
	if (!upload_commands)
	{
		if (!render_device_->submitCommandList(command_list)) return false;
		const QueueFence fence = render_device_->executeCommandLists(ECommandListType::kDirect);
		submit_timer.finish();
		const ModelUploadTimer wait_timer(&ModelUploadTimings::texture_wait_ms);
		if (!fence.valid() || !render_device_->waitForFence(fence))
		{
			LOG_ERROR("D3D12Texture", "Could not confirm completion of the texture upload at Direct fence {}.", fence.value);
			return false;
		}
	}
	return true;
}

void D3D12Texture::setGpuDebugName()
{
	SET_D3D12_RESOURCE_DEBUG_NAME(resource_.get(), getName());
}

}  // namespace render
