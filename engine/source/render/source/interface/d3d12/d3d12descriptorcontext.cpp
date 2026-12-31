#include "d3d12descriptorcontext.hpp"
#include "d3d12buffer.hpp"
#include "d3d12commandlist.hpp"
#include "d3d12renderdevice.hpp"
#include "d3d12texture.hpp"

#include <engine/core/utility/log.h>

#include <algorithm>
#include <tuple>


namespace render {

bool D3D12DescriptorContext::TableLess::operator()(std::span<const DescriptorResource> left, std::span<const DescriptorResource> right) const
{
	if (left.size() != right.size())
	{
		return left.size() < right.size();
	}

	// A buffer may have multiple views of the same type with different structured ranges.
	const auto key = [](const DescriptorResource& view)
	{
		const auto address = view.resource_type == DescriptorResource::EResourceType::kTexture
			? reinterpret_cast<uintptr_t>(view.texture) : reinterpret_cast<uintptr_t>(view.buffer);
		return std::tuple{ address, view.resource_type, view.view_type, view.mip_level, view.first_buffer_element, view.buffer_element_count };
	};
	return std::ranges::lexicographical_compare(left, right, {}, key, key);
}


D3D12_GPU_DESCRIPTOR_HANDLE D3D12DescriptorContext::getOrCreate(D3D12CommandList& commands, std::span<const DescriptorResource> resources)
{
	const auto position = tables_.lower_bound(resources);
	if (position != tables_.end() && !TableLess{}(resources, position->first))
	{
		return position->second;
	}

	D3D12RenderDevice& render_device = commands.getRenderDevice();
	const uint32_t count = static_cast<uint32_t>(resources.size());
	D3D12ShaderVisibleDescriptorHeap::Exhaustion exhaustion;
	const D3D12ShaderVisibleDescriptorHeap::Allocation allocation =
		render_device.allocateShaderDescriptors(count, descriptor_exhaustion_logged_ ? nullptr : &exhaustion);
	if (!allocation.isValid())
	{
		if (!descriptor_exhaustion_logged_)
		{
			const char* reason = exhaustion.free >= count ? "fragmented" : "insufficient free descriptors";
			LOG_WARNING("D3D12", "Command list '{}': shader-visible descriptor allocation failed: {} "
				"(type={}, capacity={}, used={}, free={}, largest free range={}, requested={})",
				commands.getName(), reason, exhaustion.heap_type, exhaustion.capacity, exhaustion.capacity - exhaustion.free, exhaustion.free,
				exhaustion.largest_free_range, count);
			descriptor_exhaustion_logged_ = true;
		}
		return {};
	}
	ranges_.push_back(allocation.range);

	const uint32_t descriptor_size = render_device.getCbvSrvUavDescriptorHeap()->getDescriptorSize();
	D3D12_CPU_DESCRIPTOR_HANDLE dst_handle = allocation.cpu;
	for (const DescriptorResource& res : resources)
	{
		D3D12_CPU_DESCRIPTOR_HANDLE src_handle = {};

		if (res.resource_type == DescriptorResource::EResourceType::kTexture)
		{
			ASSERT_MSG_RETURN_EMPTY(res.texture != nullptr, "Descriptor set contains null texture");
			const D3D12Texture& tex = static_cast<const D3D12Texture&>(*res.texture);
			commands.state_tracker_.trackDescriptorTexture(tex);
			if (res.view_type == DescriptorResource::EViewType::kUAV)
			{
				ASSERT_MSG_RETURN_EMPTY(tex.hasUav(res.mip_level), "Texture has no UAV descriptor for mip %u", res.mip_level);
				src_handle = tex.getUavHandle(res.mip_level);
			}
			else
			{
				ASSERT_MSG_RETURN_EMPTY(res.view_type == DescriptorResource::EViewType::kSRV && tex.hasSrv(), "Texture has no requested SRV");
				src_handle = tex.getSrvHandle();
			}
		}
		else if (res.resource_type == DescriptorResource::EResourceType::kBuffer)
		{
			ASSERT_MSG_RETURN_EMPTY(res.buffer != nullptr, "Descriptor set contains null buffer");
			const D3D12Buffer& buf = static_cast<const D3D12Buffer&>(*res.buffer);

			if (res.buffer_element_count != 0)
			{
				const auto& desc = buf.getDesc();
				const bool structured = (desc.usage & EBufferUsage::kStructured) != EBufferUsage(0);
				ASSERT_MSG_RETURN_EMPTY(structured && desc.stride != 0 &&
					uint64_t{res.first_buffer_element} + res.buffer_element_count <= desc.size / desc.stride,
					"Descriptor set contains an invalid structured buffer range");
				auto* device = render_device.getD3D12Device();
				if (res.view_type == DescriptorResource::EViewType::kUAV)
				{
					ASSERT_MSG_RETURN_EMPTY(buf.hasUav(), "Descriptor set contains buffer with no UAV descriptor");
					D3D12_UNORDERED_ACCESS_VIEW_DESC view{};
					view.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
					view.Buffer.FirstElement = res.first_buffer_element;
					view.Buffer.NumElements = res.buffer_element_count;
					view.Buffer.StructureByteStride = desc.stride;
					device->CreateUnorderedAccessView(buf.getResource(), nullptr, &view, dst_handle);
				}
				else
				{
					ASSERT_MSG_RETURN_EMPTY(res.view_type == DescriptorResource::EViewType::kSRV && buf.hasSrv(),
						"Descriptor set contains buffer with no SRV descriptor");
					D3D12_SHADER_RESOURCE_VIEW_DESC view{};
					view.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
					view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
					view.Buffer.FirstElement = res.first_buffer_element;
					view.Buffer.NumElements = res.buffer_element_count;
					view.Buffer.StructureByteStride = desc.stride;
					device->CreateShaderResourceView(buf.getResource(), &view, dst_handle);
				}
				dst_handle.ptr += descriptor_size;
				continue;
			}

			switch (res.view_type)
			{
			case DescriptorResource::EViewType::kSRV:
				ASSERT_MSG_RETURN_EMPTY(buf.hasSrv(), "Descriptor set contains buffer with no SRV descriptor");
				if (isAccelerationStructure(buf.getDesc().usage)) commands.trackAccelerationStructure(buf);
				src_handle = buf.getSrvHandle();
				break;
			case DescriptorResource::EViewType::kCBV:
				ASSERT_MSG_RETURN_EMPTY(buf.hasCbv(), "Descriptor set contains buffer with no CBV descriptor");
				src_handle = buf.getCbvHandle();
				break;
			case DescriptorResource::EViewType::kUAV:
				ASSERT_MSG_RETURN_EMPTY(buf.hasUav(), "Descriptor set contains buffer with no UAV descriptor");
				src_handle = buf.getUavHandle();
				break;
			default:
				ASSERT_FAIL("Descriptor set contains unknown view type");
				return {};
			}
		}

		ASSERT_MSG_RETURN_EMPTY(src_handle.ptr != 0, "Descriptor set contains an invalid source view");
		render_device.getD3D12Device()->CopyDescriptorsSimple(1, dst_handle, src_handle, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
		dst_handle.ptr += descriptor_size;
	}

	tables_.emplace_hint(position, std::vector<DescriptorResource>(resources.begin(), resources.end()), allocation.gpu);
	return allocation.gpu;
}


void D3D12DescriptorContext::retire(D3D12ShaderVisibleDescriptorHeap& heap, ECommandListType queue, FenceValue fence)
{
	heap.retire(ranges_, queue, fence);
	ranges_.clear();
	tables_.clear();
	descriptor_exhaustion_logged_ = false;
}

}  // namespace render
