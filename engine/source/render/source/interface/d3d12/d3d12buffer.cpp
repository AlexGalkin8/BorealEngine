#include "d3d12buffer.hpp"
#include "d3d12common.hpp"
#include "d3d12dxrblaslayout.hpp"
#include "d3d12renderdevice.hpp"


namespace render {

std::unique_ptr<D3D12Buffer> D3D12Buffer::create(D3D12RenderDevice& render_device, const IBuffer::Desc& desc)
{
	const bool is_acceleration_structure = isAccelerationStructure(desc.usage);
	constexpr uint32_t kAsAlignment = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT;
	if (is_acceleration_structure)
	{
		ASSERT_MSG_RETURN_NULL(desc.usage == EBufferUsage::kBottomLevelAS || desc.usage == EBufferUsage::kTopLevelAS,
			"D3D12Buffer: acceleration structure usage must be exclusive");
		ASSERT_MSG_RETURN_NULL(desc.stride == 0 && (desc.alignment == 0 || desc.alignment == kAsAlignment),
			"D3D12Buffer: acceleration structures require zero stride and default or 256-byte alignment");
		ASSERT_MSG_RETURN_NULL(desc.size != 0 && desc.size % kAsAlignment == 0,
			"D3D12Buffer: acceleration structure capacity must be a nonzero multiple of 256 bytes");
		const auto& support = render_device.getInfo().ray_tracing;
		if (!support.tier_query_succeeded || !support.dxr_tier) return nullptr;
	}

	const bool is_typed_uint = (desc.usage & EBufferUsage::kTypedUint32) != EBufferUsage(0);
	const EBufferUsage incompatible = EBufferUsage::kRaw | EBufferUsage::kStructured;
	ASSERT_MSG_RETURN_NULL(!is_typed_uint || ((desc.usage & incompatible) == EBufferUsage(0) && desc.size % sizeof(uint32_t) == 0),
		"D3D12Buffer: typed uint views require whole uint elements and a single buffer view type");
	const bool is_copy_upload = desc.usage == EBufferUsage::kCopyUpload;
	ASSERT_MSG_RETURN_NULL(is_copy_upload || (desc.usage & EBufferUsage::kCopyUpload) == EBufferUsage(0),
		"D3D12Buffer: copy upload buffers cannot have shader or input bindings");
	const bool is_cpu_writable = is_copy_upload ||
		(desc.usage & EBufferUsage::kCpuWrite) != EBufferUsage(0) ||
		(desc.usage & EBufferUsage::kConstant) != EBufferUsage(0);

	const bool is_readback = (desc.usage & EBufferUsage::kCpuRead) != EBufferUsage(0);
	ASSERT_MSG_RETURN_NULL(!is_readback || desc.usage == EBufferUsage::kCpuRead,
		"D3D12Buffer: readback buffers cannot be used as shader, upload or input buffers");

	const auto heap = is_readback ? D3D12_HEAP_TYPE_READBACK : (is_cpu_writable ? D3D12_HEAP_TYPE_UPLOAD : D3D12_HEAP_TYPE_DEFAULT);

	D3D12_RESOURCE_FLAGS resource_flags = D3D12_RESOURCE_FLAG_NONE;
	if (is_acceleration_structure || (desc.usage & EBufferUsage::kUnorderedAccess) != EBufferUsage(0))
		resource_flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

	D3D12_RESOURCE_DESC resource_desc = {};
	resource_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	resource_desc.Width = desc.size;
	resource_desc.Height = 1;
	resource_desc.DepthOrArraySize = 1;
	resource_desc.MipLevels = 1;
	resource_desc.Format = DXGI_FORMAT_UNKNOWN;
	resource_desc.SampleDesc.Count = 1;
	resource_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	resource_desc.Flags = resource_flags;

	D3D12_RESOURCE_STATES initial_state = D3D12_RESOURCE_STATE_COMMON;
	if (is_acceleration_structure) initial_state = D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE;
	else if (is_readback) initial_state = D3D12_RESOURCE_STATE_COPY_DEST;
	else if (is_cpu_writable) initial_state = D3D12_RESOURCE_STATE_GENERIC_READ;

	D3D12Resource resource;
	if (!render_device.allocateResource(resource, heap, resource_desc, initial_state)) return nullptr;

	D3D12OwnedDescriptor srv_descriptor;
	D3D12OwnedDescriptor cbv_descriptor;
	D3D12OwnedDescriptor uav_descriptor;

	if (is_acceleration_structure)
	{
		const D3D12_GPU_VIRTUAL_ADDRESS address = resource->GetGPUVirtualAddress();
		ASSERT_MSG_RETURN_NULL(address && address % kAsAlignment == 0, "D3D12Buffer: invalid acceleration structure address");
		if (desc.usage == EBufferUsage::kTopLevelAS)
		{
			D3D12DescriptorHeap* descriptor_heap = render_device.getCbvSrvUavCpuDescriptorHeap();
			const auto alloc = descriptor_heap->allocate();
			ASSERT_MSG_RETURN_NULL(alloc.isValid(), "D3D12Buffer: failed to allocate TLAS SRV");

			D3D12_SHADER_RESOURCE_VIEW_DESC srv_desc = {};
			srv_desc.ViewDimension = D3D12_SRV_DIMENSION_RAYTRACING_ACCELERATION_STRUCTURE;
			srv_desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
			srv_desc.RaytracingAccelerationStructure.Location = address;
			render_device.getD3D12Device()->CreateShaderResourceView(nullptr, &srv_desc, alloc.cpu);
			srv_descriptor.reset(descriptor_heap, alloc);
		}
	}
	else if (is_typed_uint || (desc.usage & EBufferUsage::kStructured) != EBufferUsage(0))
	{
		const uint32_t stride = is_typed_uint ? sizeof(uint32_t) : desc.stride;
		ASSERT_MSG_RETURN_NULL(stride > 0, "D3D12Buffer: stride must be > 0 for structured buffer");

		auto alloc = render_device.getCbvSrvUavCpuDescriptorHeap()->allocate();
		ASSERT_MSG_RETURN_NULL(alloc.isValid(), "D3D12Buffer: failed to allocate SRV");

		D3D12_SHADER_RESOURCE_VIEW_DESC srv_desc = {};
		srv_desc.Format = is_typed_uint ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_UNKNOWN;
		srv_desc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
		srv_desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		srv_desc.Buffer.FirstElement = 0;
		srv_desc.Buffer.NumElements = static_cast<UINT>(desc.size / stride);
		srv_desc.Buffer.StructureByteStride = is_typed_uint ? 0 : stride;
		srv_desc.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_NONE;

		render_device.getD3D12Device()->CreateShaderResourceView(
			resource.get(), &srv_desc, alloc.cpu);
		srv_descriptor.reset(render_device.getCbvSrvUavCpuDescriptorHeap(), alloc);
	}
	// SRV — raw byte address buffer
	else if ((desc.usage & EBufferUsage::kRaw) != EBufferUsage(0))
	{
		auto alloc = render_device.getCbvSrvUavCpuDescriptorHeap()->allocate();
		ASSERT_MSG_RETURN_NULL(alloc.isValid(), "D3D12Buffer: failed to allocate raw SRV");

		D3D12_SHADER_RESOURCE_VIEW_DESC srv_desc = {};
		srv_desc.Format = DXGI_FORMAT_R32_TYPELESS;
		srv_desc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
		srv_desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		srv_desc.Buffer.FirstElement = 0;
		srv_desc.Buffer.NumElements = static_cast<UINT>(desc.size / 4);
		srv_desc.Buffer.StructureByteStride = 0;
		srv_desc.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;

		render_device.getD3D12Device()->CreateShaderResourceView(
			resource.get(), &srv_desc, alloc.cpu);
		srv_descriptor.reset(render_device.getCbvSrvUavCpuDescriptorHeap(), alloc);
	}

	// CBV
	if ((desc.usage & EBufferUsage::kConstant) != EBufferUsage(0))
	{
		ASSERT_MSG_RETURN_NULL(desc.size % 256 == 0,
			"D3D12Buffer: constant buffer size must be aligned to 256 bytes");

		auto alloc = render_device.getCbvSrvUavCpuDescriptorHeap()->allocate();
		ASSERT_MSG_RETURN_NULL(alloc.isValid(), "D3D12Buffer: failed to allocate CBV");

		D3D12_CONSTANT_BUFFER_VIEW_DESC cbv_desc = {};
		cbv_desc.BufferLocation = resource->GetGPUVirtualAddress();
		cbv_desc.SizeInBytes = static_cast<UINT>(desc.size);

		render_device.getD3D12Device()->CreateConstantBufferView(&cbv_desc, alloc.cpu);
		cbv_descriptor.reset(render_device.getCbvSrvUavCpuDescriptorHeap(), alloc);
	}

	// UAV
	if ((desc.usage & EBufferUsage::kUnorderedAccess) != EBufferUsage(0))
	{
		const uint32_t stride = is_typed_uint ? sizeof(uint32_t) : desc.stride;
		ASSERT_MSG_RETURN_NULL(stride > 0, "D3D12Buffer: stride must be > 0 for UAV buffer");

		auto alloc = render_device.getCbvSrvUavCpuDescriptorHeap()->allocate();
		ASSERT_MSG_RETURN_NULL(alloc.isValid(), "D3D12Buffer: failed to allocate UAV");

		D3D12_UNORDERED_ACCESS_VIEW_DESC uav_desc = {};
		uav_desc.Format = is_typed_uint ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_UNKNOWN;
		uav_desc.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
		uav_desc.Buffer.FirstElement = 0;
		uav_desc.Buffer.NumElements = static_cast<UINT>(desc.size / stride);
		uav_desc.Buffer.StructureByteStride = is_typed_uint ? 0 : stride;
		uav_desc.Buffer.CounterOffsetInBytes = 0;
		uav_desc.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_NONE;

		render_device.getD3D12Device()->CreateUnorderedAccessView(
			resource.get(), nullptr, &uav_desc, alloc.cpu);
		uav_descriptor.reset(render_device.getCbvSrvUavCpuDescriptorHeap(), alloc);
	}

	auto buffer = std::unique_ptr<D3D12Buffer>(new D3D12Buffer(
		desc, std::move(resource),
		std::move(srv_descriptor),
		std::move(cbv_descriptor),
		std::move(uav_descriptor)));
	if (is_acceleration_structure) buffer->timeline_->state = initial_state;
	if (desc.usage == EBufferUsage::kBottomLevelAS) buffer->blas_layout_ = std::make_unique<D3D12DxrBlasLayout>(desc.size);
	if (is_cpu_writable)
	{
		// Callers publish a new data revision immediately after upload(). Make a failed Map a creation failure.
		void* mapped = nullptr;
		const D3D12_RANGE no_reads{};
		const HRESULT result = buffer->resource_->Map(0, &no_reads, &mapped);
		if (FAILED(result))
		{
			render_device.reportResourceFailure(result, "Map", heap, resource_desc);
			return nullptr;
		}
		buffer->upload_address_ = static_cast<std::byte*>(mapped);
	}
#ifndef BOREAL_DEPLOY
	if (heap == D3D12_HEAP_TYPE_DEFAULT)
	{
		buffer->default_heap_bytes_ = buffer->getAllocationSize();
	}
#endif
	return buffer;
}


void D3D12Buffer::upload(const void* data, size_t size, size_t offset)
{
	ASSERT_MSG_RETURN_VOID(data && offset <= desc_.size && size <= desc_.size - offset,
		"D3D12Buffer::upload: invalid data or range exceeds buffer capacity");
	ASSERT_MSG_RETURN_VOID(upload_address_, "D3D12Buffer::upload requires a CPU-writable buffer");
	std::memcpy(upload_address_ + offset, data, size);
}


bool D3D12Buffer::read(void* data, size_t size) const
{
	ASSERT_MSG_RETURN(desc_.usage == EBufferUsage::kCpuRead && data && size != 0 && size <= desc_.size, false,
		"D3D12Buffer::read: expected valid data and size for a readback buffer");
	void* mapped = nullptr;
	const D3D12_RANGE read_range{ 0, size };
	D3D12_ASSERT_RETURN(resource_->Map(0, &read_range, &mapped), false);
	std::memcpy(data, mapped, size);
	const D3D12_RANGE written_range = {};
	resource_->Unmap(0, &written_range);
	return true;
}


D3D12Buffer::~D3D12Buffer()
{
	if (upload_address_) resource_->Unmap(0, nullptr);
}


D3D12Buffer::D3D12Buffer(
	const Desc& desc,
	D3D12Resource&& resource,
	D3D12OwnedDescriptor&& srv_descriptor,
	D3D12OwnedDescriptor&& cbv_descriptor,
	D3D12OwnedDescriptor&& uav_descriptor)
	: IBuffer(desc)
	, resource_(std::move(resource))
	, srv_descriptor_(std::move(srv_descriptor))
	, cbv_descriptor_(std::move(cbv_descriptor))
	, uav_descriptor_(std::move(uav_descriptor))
{}


D3D12_CPU_DESCRIPTOR_HANDLE D3D12Buffer::getSrvHandle() const
{
	return srv_descriptor_.getCpuHandle();
}


D3D12_CPU_DESCRIPTOR_HANDLE D3D12Buffer::getCbvHandle() const
{
	return cbv_descriptor_.getCpuHandle();
}


D3D12_CPU_DESCRIPTOR_HANDLE D3D12Buffer::getUavHandle() const
{
	return uav_descriptor_.getCpuHandle();
}


void D3D12Buffer::setGpuDebugName()
{
	SET_D3D12_RESOURCE_DEBUG_NAME(resource_.get(), getName());
}

}  // namespace render
