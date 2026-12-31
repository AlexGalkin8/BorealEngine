#include "d3d12commandlist.hpp"
#include "d3d12renderdevice.hpp"
#include "d3d12swapchain.hpp"
#include "d3d12texture.hpp"
#include "d3d12buffer.hpp"
#include "d3d12pipelinestate.hpp"
#include "d3d12fence.hpp"
#include "d3d12common.hpp"

#include "interface/commandlist.h"
#include "interface/swapchain.h"

#ifdef BOREAL_PROFILING
#include "debug/gpucommandlistprofiler.hpp"
#endif

#include <engine/core/utility/log.h>

#include <algorithm>
#include <cstring>
#include <span>

#ifdef USE_PIX
#include <pix3.h>
#endif


namespace render {

#ifdef USE_PIX
[[maybe_unused]] static constexpr bool kRecordDebugGroups = true;
#else
[[maybe_unused]] static constexpr bool kRecordDebugGroups = false;
#endif

// Create --------------------------------------------------------------------

std::unique_ptr<D3D12CommandList> D3D12CommandList::create(IRenderDevice& render_device, ECommandListType type)
{
	D3D12RenderDevice& d3d12_device = static_cast<D3D12RenderDevice&>(render_device);
	ID3D12Device9* device = d3d12_device.getD3D12Device();

	Microsoft::WRL::ComPtr<ID3D12CommandAllocator> command_allocator;
	D3D12_ASSERT_RETURN_NULL(device->CreateCommandAllocator(translateCommandListType(type), IID_PPV_ARGS(&command_allocator)));

	Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> command_list;
	D3D12_ASSERT_RETURN_NULL(device->CreateCommandList(
		0, translateCommandListType(type),
		command_allocator.Get(), nullptr,
		IID_PPV_ARGS(&command_list)));

	// Command list starts in recording state, close it immediately
	D3D12_ASSERT_RETURN_NULL(command_list->Close());

	return std::unique_ptr<D3D12CommandList>(new D3D12CommandList(render_device, type, command_list.Detach(), command_allocator.Detach()));
}


// Frame ---------------------------------------------------------------------

bool D3D12CommandList::beginRecording()
{
	ASSERT_MSG_RETURN(!is_recording_, false, "CommandList: begin() called while already recording");
	ASSERT_MSG_RETURN(context_.descriptors().empty(), false, "CommandList: descriptor tables were not retired");

	D3D12_ASSERT_RETURN(command_allocator_->Reset(), false);
	D3D12_ASSERT_RETURN(command_list_->Reset(command_allocator_, nullptr), false);
	// The queue's pool only reacquires a submitted list after its fence completes.
	upload_allocator_.reset();
	state_tracker_.reset();

	context_.resetBindings();
#ifndef BOREAL_DEPLOY
	triangle_list_ = false;
	draw_call_count_ = 0;
	triangle_count_ = 0;
	compute_dispatch_count_ = 0;
#endif
	if (type_ != ECommandListType::kCopy)
	{
		restoreDescriptorHeap();
	}

	is_recording_ = true;
#ifdef BOREAL_PROFILING
	has_timestamp_result_ = false;
	// Retry a failed allocation once per recording. Unsupported queues never set a frequency.
	if (!timestamp_heap_ && timestamp_frequency_) timestamp_init_attempted_ = false;
	time_query_count_ = 0;
	open_time_queries_.reset();
	collect_gpu_work_ = getRenderDevice().isGpuWorkCollectionEnabled() && !getName().empty();
	GpuCommandListProfiler::beginRecording(*this, profiler_, kRecordDebugGroups, collect_gpu_work_);
#endif
	return true;
}


void D3D12CommandList::restoreDescriptorHeap()
{
	ID3D12DescriptorHeap* descriptor_heaps[] = { getRenderDevice().getCbvSrvUavDescriptorHeap()->getHeap() };
	command_list_->SetDescriptorHeaps(_countof(descriptor_heaps), descriptor_heaps);
	context_.resetBindings();
}


bool D3D12CommandList::endRecording()
{
	ASSERT_MSG_RETURN(is_recording_, false, "CommandList: end() called without begin()");
	flushBarriers();
#ifdef BOREAL_PROFILING
	GpuCommandListProfiler::endRecording(*this);
	if (open_time_queries_.any())
	{
		ASSERT_MSG(false, "End time queries before submitting the command list");
		for (uint32_t index = 0; index < time_query_count_; ++index)
		{
			if (open_time_queries_.test(index))
			{
				endTimeQuery({ index });
			}
		}
	}
	if (time_query_count_ != 0)
	{
		const uint32_t timestamp_count = time_query_count_ * kTimestampsPerQuery;
		command_list_->ResolveQueryData(timestamp_heap_, D3D12_QUERY_TYPE_TIMESTAMP, 0, timestamp_count, timestamp_readback_.get(), 0);
	}
#endif
	D3D12_ASSERT_RETURN(command_list_->Close(), false);
#ifdef BOREAL_PROFILING
	has_timestamp_result_ = time_query_count_ != 0;
#endif
	is_recording_ = false;
	return true;
}


void D3D12CommandList::retainUploadResource(const D3D12Resource& resource)
{
	upload_resources_.push_back(resource);
}


#ifdef BOREAL_PROFILING
TimeQuery D3D12CommandList::beginTimeQuery()
{
	ASSERT_MSG_RETURN_EMPTY(is_recording_, "Time queries require a recording command list");
	if (!timestamp_init_attempted_)
	{
		timestamp_init_attempted_ = true;
		initGpuTimestamps();
	}
	if (!timestamp_heap_ || time_query_count_ == kMaxTimeQueries)
	{
		return {};
	}

	const TimeQuery query{ time_query_count_++ };
	open_time_queries_.set(query.index);
	flushBarriers();
	command_list_->EndQuery(timestamp_heap_, D3D12_QUERY_TYPE_TIMESTAMP, query.index * kTimestampsPerQuery);
	return query;
}


void D3D12CommandList::endTimeQuery(TimeQuery query)
{
	ASSERT_MSG_RETURN_VOID(is_recording_ && query.index < time_query_count_ && open_time_queries_.test(query.index),
		"End an open time query on its recording command list");

	flushBarriers();
	command_list_->EndQuery(timestamp_heap_, D3D12_QUERY_TYPE_TIMESTAMP, query.index * kTimestampsPerQuery + 1);
	open_time_queries_.reset(query.index);
}
#endif


#ifndef BOREAL_DEPLOY
#ifdef USE_PIX
void D3D12CommandList::beginDebugGroup(const char* name)
{
	ASSERT_MSG_RETURN_VOID(is_recording_, "Debug groups require a recording command list");
	PIXBeginEvent(command_list_, PIX_COLOR_DEFAULT, "%s", name);
}


void D3D12CommandList::endDebugGroup()
{
	ASSERT_MSG_RETURN_VOID(is_recording_, "Debug groups must end while their command list is recording");
	PIXEndEvent(command_list_);
}
#else
void D3D12CommandList::beginDebugGroup(const char*)
{}


void D3D12CommandList::endDebugGroup()
{}
#endif
#endif


// Resource barriers ---------------------------------------------------------

void D3D12CommandList::requireTextureStates(std::span<ITexture* const> textures, EResourceState state)
{
	ASSERT_MSG_RETURN_VOID(is_recording_, "Texture state tracking requires a recording list");
	state_tracker_.requireTextureStates(textures, state);
}


void D3D12CommandList::transitionTexture(ITexture& texture, EResourceState from, EResourceState to)
{
	ITexture* target = &texture;
	transitionTextures({ &target, 1 }, from, to);
}


void D3D12CommandList::transitionTextures(std::span<ITexture* const> textures, EResourceState from, EResourceState to)
{
	ASSERT_MSG_RETURN_VOID(is_recording_, "Texture transitions require a recording command list");
	state_tracker_.transitionTextures(textures, from, to);
}


void D3D12CommandList::requireBufferState(IBuffer& buffer, EResourceState state)
{
	ASSERT_MSG_RETURN_VOID(is_recording_, "Buffer tracking requires a recording list");
	state_tracker_.requireBufferState(buffer, state);
}


void D3D12CommandList::transitionBuffer(IBuffer& buffer, EResourceState from, EResourceState to)
{
	ASSERT_MSG_RETURN_VOID(is_recording_, "Buffer transitions require a recording command list");
	state_tracker_.transitionBuffer(buffer, from, to);
}


void D3D12CommandList::trackAccelerationStructure(const IBuffer& buffer)
{
	ASSERT_MSG_RETURN_VOID(is_recording_, "Acceleration structure tracking requires a recording list");
	state_tracker_.trackAccelerationStructure(buffer);
}


void D3D12CommandList::bufferUavBarrier(const IBuffer& buffer)
{
	ASSERT_MSG_RETURN_VOID(is_recording_ && getType() != ECommandListType::kCopy, "Buffer UAV barriers require a direct or compute list");
	state_tracker_.bufferUavBarrier(buffer);
}


void D3D12CommandList::textureUavBarrier(const ITexture& texture)
{
	ASSERT_MSG_RETURN_VOID(is_recording_ && getType() != ECommandListType::kCopy, "Texture UAV barriers require a direct or compute list");
	state_tracker_.textureUavBarrier(texture);
}


UploadAllocation D3D12CommandList::allocateUpload(size_t size, size_t alignment)
{
	ASSERT_MSG_RETURN_EMPTY(is_recording_, "Upload memory requires a recording command list");
	return upload_allocator_.allocate(size, alignment);
}


UploadAllocation D3D12CommandList::allocateTextureUpload(size_t size, bool batch_upload)
{
	ASSERT_MSG_RETURN_EMPTY(is_recording_ && getType() == ECommandListType::kDirect, "Texture upload requires a recording direct command list");
	using EAllocationType = D3D12UploadAllocator::EAllocationType;
	const EAllocationType type = batch_upload ? EAllocationType::kTextureBatch : EAllocationType::kTexture;
	return upload_allocator_.allocate(size, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT, type);
}


bool D3D12CommandList::uploadBuffer(IBuffer& buffer, const void* data, size_t size)
{
	ASSERT_MSG_RETURN(!isAccelerationStructure(buffer.getDesc().usage), false, "Cannot upload directly to an acceleration structure");
	ASSERT_MSG_RETURN(is_recording_ && data && size != 0 && size <= buffer.getDesc().size, false,
		"Buffer upload requires a recording list and valid data");
	D3D12Buffer& destination = static_cast<D3D12Buffer&>(buffer);
	ID3D12Resource& resource = *destination.getResource();
	D3D12_HEAP_PROPERTIES destination_heap = {};
	D3D12_ASSERT_RETURN(resource.GetHeapProperties(&destination_heap, nullptr), false);
	ASSERT_MSG_RETURN(destination_heap.Type == D3D12_HEAP_TYPE_DEFAULT, false, "Buffer upload requires a GPU-local destination");

	const UploadAllocation staging = allocateUpload(size, 4);
	if (!staging.isValid())
	{
		return false;
	}
	std::memcpy(staging.data, data, size);

	retainUploadResource(destination.resource_);
	state_tracker_.requireBufferState(buffer, EResourceState::kCopyDest);
	const auto& upload_buffer = static_cast<const D3D12Buffer&>(*staging.buffer);
	flushBarriers();
	command_list_->CopyBufferRegion(&resource, 0, upload_buffer.getResource(), staging.offset, size);

	// Compute uploads feed traversal constants, compacted roots and counters.
	if (getType() == ECommandListType::kCompute)
	{
		state_tracker_.requireBufferState(buffer, EResourceState::kShaderResource);
	}
	// Copy queue buffers decay to COMMON at the end of the batch.
	if (getType() == ECommandListType::kDirect)
	{
		state_tracker_.finishBufferUpload(resource, buffer.getDesc().usage);
	}
	return true;
}


void D3D12CommandList::copyBufferToReadback(const IBuffer& source, IBuffer& destination, size_t size, size_t source_offset)
{
	ASSERT_MSG_RETURN_VOID(!isAccelerationStructure(source.getDesc().usage), "Cannot copy an acceleration structure as raw buffer data");
	if (access_tracker_)
	{
		access_tracker_->buffer(const_cast<IBuffer&>(source), EResourceState::kCopySrc);
	}
	const size_t source_size = source.getDesc().size;
	ASSERT_MSG_RETURN_VOID(is_recording_ && destination.getDesc().usage == EBufferUsage::kCpuRead && &source != &destination &&
		size != 0 && source_offset <= source_size && size <= source_size - source_offset && size <= destination.getDesc().size,
		"Invalid buffer readback copy");
	flushBarriers();
	command_list_->CopyBufferRegion(static_cast<D3D12Buffer&>(destination).getResource(), 0,
		static_cast<const D3D12Buffer&>(source).getResource(), source_offset, size);
}


// Output --------------------------------------------------------------------

void D3D12CommandList::setRenderTarget(ITexture& render_target, ITexture* depth_stencil)
{
	setRenderTargets({ &render_target }, depth_stencil);
}


void D3D12CommandList::setRenderTargets(std::initializer_list<ITexture*> render_targets, ITexture* depth_stencil, uint32_t array_slice)
{
	if (access_tracker_)
	{
		for (auto* color : render_targets)
			if (color) access_tracker_->texture(*color, EResourceState::kRenderTarget);
		if (depth_stencil) access_tracker_->texture(*depth_stencil, EResourceState::kDepthWrite);
	}
	ASSERT_MSG_RETURN_VOID(render_targets.size() <= D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT, "Too many render targets");
	D3D12_CPU_DESCRIPTOR_HANDLE rtv_handles[D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
	UINT count = 0;
	for (ITexture* render_target : render_targets)
	{
		ASSERT_MSG_RETURN_VOID(render_target != nullptr, "Render target texture is null");
		if (depth_stencil)
		{
			ASSERT_MSG_RETURN_VOID(render_target->getWidth() == depth_stencil->getWidth() &&
				render_target->getHeight() == depth_stencil->getHeight(),
				"Render target (%u x %u) and depth target (%u x %u) must have the same dimensions",
				render_target->getWidth(), render_target->getHeight(), depth_stencil->getWidth(), depth_stencil->getHeight());
		}
		D3D12Texture& texture = static_cast<D3D12Texture&>(*render_target);
		ASSERT_MSG_RETURN_VOID(texture.hasRtv(array_slice), "Render target texture has no RTV for array slice %u", array_slice);
		rtv_handles[count++] = texture.getRtvHandle(array_slice);
	}

	D3D12_CPU_DESCRIPTOR_HANDLE dsv_handle = {};
	if (depth_stencil)
	{
		D3D12Texture& texture = static_cast<D3D12Texture&>(*depth_stencil);
		ASSERT_MSG_RETURN_VOID(texture.hasDsv(array_slice), "Depth texture has no DSV for array slice %u", array_slice);
		dsv_handle = texture.getDsvHandle(array_slice);
	}
	flushBarriers();
	command_list_->OMSetRenderTargets(count, rtv_handles, FALSE, depth_stencil ? &dsv_handle : nullptr);
}


void D3D12CommandList::setDepthStencil(ITexture& depth_stencil, uint32_t array_slice)
{
	if (access_tracker_) access_tracker_->texture(depth_stencil, EResourceState::kDepthWrite);
	D3D12Texture& d3d12_texture = static_cast<D3D12Texture&>(depth_stencil);
	ASSERT_MSG_RETURN_VOID(d3d12_texture.hasDsv(array_slice), "Depth texture has no DSV for array slice %u", array_slice);

	const D3D12_CPU_DESCRIPTOR_HANDLE dsv_handle = d3d12_texture.getDsvHandle(array_slice);
	flushBarriers();
	command_list_->OMSetRenderTargets(0, nullptr, FALSE, &dsv_handle);
}


bool D3D12CommandList::clearBufferUavUint(IBuffer& buffer, uint32_t value)
{
	if (access_tracker_) access_tracker_->buffer(buffer, EResourceState::kUnorderedAccess);
	ASSERT_MSG_RETURN(is_recording_ && getType() != ECommandListType::kCopy, false,
		"Buffer UAV clear requires a direct or compute list");
	D3D12Buffer& d3d12_buffer = static_cast<D3D12Buffer&>(buffer);
	ASSERT_MSG_RETURN(d3d12_buffer.hasUav() && (buffer.getDesc().usage & EBufferUsage::kTypedUint32) != EBufferUsage(0),
		false, "Buffer UAV clear requires a typed uint view");

	const DescriptorResource resource = DescriptorResource::bufferUAV(&buffer);
	const D3D12_GPU_DESCRIPTOR_HANDLE gpu_handle = context_.descriptors().getOrCreate(*this, std::span{ &resource, 1u });
	if (gpu_handle.ptr == 0)
	{
		return false;
	}

	const UINT values[] = { value, value, value, value };
	flushBarriers();
	command_list_->ClearUnorderedAccessViewUint(gpu_handle, d3d12_buffer.getUavHandle(), d3d12_buffer.getResource(), values, 0, nullptr);
	bufferUavBarrier(buffer);
	return true;
}


void D3D12CommandList::clearRenderTarget(ITexture& render_target, float r, float g, float b, float a, uint32_t array_slice)
{
	if (access_tracker_) access_tracker_->texture(render_target, EResourceState::kRenderTarget);
	D3D12Texture& d3d12_texture = static_cast<D3D12Texture&>(render_target);
	ASSERT_MSG_RETURN_VOID(d3d12_texture.hasRtv(array_slice), "Render target texture has no RTV for array slice %u", array_slice);

	const float clear_color[] = { r, g, b, a };
	flushBarriers();
	command_list_->ClearRenderTargetView(d3d12_texture.getRtvHandle(array_slice), clear_color, 0, nullptr);
}


void D3D12CommandList::clearDepthStencil(ITexture& depth_stencil, float depth, uint8_t stencil, uint32_t array_slice)
{
	if (access_tracker_) access_tracker_->texture(depth_stencil, EResourceState::kDepthWrite, true);
	D3D12Texture& d3d12_texture = static_cast<D3D12Texture&>(depth_stencil);
	ASSERT_MSG_RETURN_VOID(d3d12_texture.hasDsv(array_slice), "Depth texture has no DSV for array slice %u", array_slice);

	D3D12_CLEAR_FLAGS clear_flags = D3D12_CLEAR_FLAG_DEPTH;
	if (depth_stencil.getDesc().format == ETextureFormat::D24_Unorm_S8_Uint)
	{
		clear_flags |= D3D12_CLEAR_FLAG_STENCIL;
	}
	flushBarriers();
	command_list_->ClearDepthStencilView(d3d12_texture.getDsvHandle(array_slice), clear_flags, depth, stencil, 0, nullptr);
}


void D3D12CommandList::setViewport(float x, float y, float width, float height)
{
	D3D12_VIEWPORT viewport = {};
	viewport.TopLeftX = x;
	viewport.TopLeftY = y;
	viewport.Width = width;
	viewport.Height = height;
	viewport.MinDepth = 0.0f;
	viewport.MaxDepth = 1.0f;

	command_list_->RSSetViewports(1, &viewport);
}


void D3D12CommandList::setScissorRect(int32_t left, int32_t top, int32_t right, int32_t bottom)
{
	D3D12_RECT scissor_rect = {};
	scissor_rect.left = left;
	scissor_rect.top = top;
	scissor_rect.right = right;
	scissor_rect.bottom = bottom;

	command_list_->RSSetScissorRects(1, &scissor_rect);
}


// Pipeline ------------------------------------------------------------------

void D3D12CommandList::setPipelineState(IPipelineState& pipeline_state)
{
	ASSERT_MSG_RETURN_VOID(is_recording_, "PSO binding requires a recording command list");
	context_.setPipelineState(*command_list_, type_, pipeline_state);
}


void D3D12CommandList::setPrimitiveTopology(EPrimitiveTopology topology)
{
	D3D12_PRIMITIVE_TOPOLOGY d3d12_topology = D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
	switch (topology)
	{
	case EPrimitiveTopology::kPoint:    d3d12_topology = D3D_PRIMITIVE_TOPOLOGY_POINTLIST;    break;
	case EPrimitiveTopology::kLine:     d3d12_topology = D3D_PRIMITIVE_TOPOLOGY_LINELIST;     break;
	case EPrimitiveTopology::kTriangle: d3d12_topology = D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST; break;
	case EPrimitiveTopology::kPatch:    d3d12_topology = D3D_PRIMITIVE_TOPOLOGY_1_CONTROL_POINT_PATCHLIST; break;
	}
	command_list_->IASetPrimitiveTopology(d3d12_topology);
#ifndef BOREAL_DEPLOY
	triangle_list_ = d3d12_topology == D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
#endif
}


void D3D12CommandList::setGraphicsRoot32BitConstants(uint32_t root_parameter_index, uint32_t num_32bit_values,
	const void* data, uint32_t dest_offset_32bit_values)
{
	ASSERT_MSG_RETURN_VOID(is_recording_, "Called while not recording");
	ASSERT_MSG_RETURN_VOID(data != nullptr, "data is null");

	command_list_->SetGraphicsRoot32BitConstants(root_parameter_index, num_32bit_values, data, dest_offset_32bit_values);
}


void D3D12CommandList::setComputeRoot32BitConstants(uint32_t root_parameter_index, uint32_t num_32bit_values,
	const void* data, uint32_t dest_offset_32bit_values)
{
	ASSERT_MSG_RETURN_VOID(is_recording_ && context_.computeBound(), "Compute constants require a bound compute pipeline");
	ASSERT_MSG_RETURN_VOID(data != nullptr, "Compute constants data is null");

	command_list_->SetComputeRoot32BitConstants(root_parameter_index, num_32bit_values, data, dest_offset_32bit_values);
}


void D3D12CommandList::setComputeRootConstantBuffer(uint32_t root_parameter_index, const UploadAllocation& constants)
{
	ASSERT_MSG_RETURN_VOID(is_recording_ && context_.computeBound() && constants.isValid(), "Compute CBV requires a pipeline and upload data");
	ASSERT_MSG_RETURN_VOID(constants.offset % D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT == 0, "Compute CBV offset must be aligned");
	const D3D12Buffer& buffer = static_cast<const D3D12Buffer&>(*constants.buffer);
	command_list_->SetComputeRootConstantBufferView(root_parameter_index, buffer.getResource()->GetGPUVirtualAddress() + constants.offset);
}


void D3D12CommandList::setDescriptorSet(uint32_t root_parameter_index, std::span<const DescriptorResource> resources)
{
	if (access_tracker_) access_tracker_->descriptors(resources);
	ASSERT_MSG_RETURN_VOID(is_recording_, "Called while not recording");
	context_.setDescriptorSet(*this, *command_list_, root_parameter_index, resources);
}


bool D3D12CommandList::hasDescriptorBindingFailure() const
{
	return context_.hasDescriptorBindingFailure();
}


// Input ---------------------------------------------------------------------

void D3D12CommandList::setVertexBuffer(const IBuffer& buffer, uint32_t stride, uint32_t offset)
{
	const D3D12Buffer& d3d12_buffer = static_cast<const D3D12Buffer&>(buffer);

	D3D12_VERTEX_BUFFER_VIEW vbv = {};
	vbv.BufferLocation = d3d12_buffer.getResource()->GetGPUVirtualAddress() + offset;
	vbv.SizeInBytes = static_cast<UINT>(d3d12_buffer.getDesc().size - offset);
	vbv.StrideInBytes = stride;

	command_list_->IASetVertexBuffers(0, 1, &vbv);
}


void D3D12CommandList::setIndexBuffer(const IBuffer& buffer, uint32_t offset)
{
	const D3D12Buffer& d3d12_buffer = static_cast<const D3D12Buffer&>(buffer);

	D3D12_INDEX_BUFFER_VIEW ibv = {};
	ibv.BufferLocation = d3d12_buffer.getResource()->GetGPUVirtualAddress() + offset;
	ibv.SizeInBytes = static_cast<UINT>(d3d12_buffer.getDesc().size - offset);
	ibv.Format = DXGI_FORMAT_R32_UINT;

	command_list_->IASetIndexBuffer(&ibv);
}

IndexedGeometryArguments D3D12CommandList::getIndexedGeometryArguments(const IBuffer& vertices, uint32_t stride, const IBuffer& indices) const
{
	const D3D12Buffer& vertex_buffer = static_cast<const D3D12Buffer&>(vertices);
	const D3D12Buffer& index_buffer = static_cast<const D3D12Buffer&>(indices);
	const D3D12_VERTEX_BUFFER_VIEW vbv{ vertex_buffer.getResource()->GetGPUVirtualAddress(), static_cast<UINT>(vertices.getDesc().size), stride };
	const D3D12_INDEX_BUFFER_VIEW ibv{ index_buffer.getResource()->GetGPUVirtualAddress(), static_cast<UINT>(indices.getDesc().size),
		DXGI_FORMAT_R32_UINT };
	IndexedGeometryArguments geometry{};
	static_assert(sizeof(geometry) == sizeof(vbv) + sizeof(ibv));
	static_assert(sizeof(IndexedGeometryDraw) == sizeof(geometry) + sizeof(uint32_t) + sizeof(D3D12_DRAW_INDEXED_ARGUMENTS));
	std::memcpy(geometry.words, &vbv, sizeof(vbv));
	std::memcpy(geometry.words + sizeof(vbv) / sizeof(uint32_t), &ibv, sizeof(ibv));
	return geometry;
}


// Draw ----------------------------------------------------------------------

void D3D12CommandList::draw(uint32_t vertex_count, uint32_t vertex_start_offset)
{
	drawInstanced(vertex_count, 1, vertex_start_offset, 0);
}


void D3D12CommandList::drawIndexed(uint32_t index_count, uint32_t start_index_location, int32_t base_vertex_location)
{
	drawIndexedInstanced(index_count, 1, start_index_location, base_vertex_location, 0);
}


void D3D12CommandList::drawIndexedIndirect(const IBuffer& arguments, size_t byte_offset)
{
	if (access_tracker_) access_tracker_->buffer(const_cast<IBuffer&>(arguments), EResourceState::kIndirectArgument);
	ASSERT_MSG_RETURN_VOID(is_recording_ && context_.graphicsBound(),
		"Indirect draw requires a bound graphics pipeline");
	const size_t size = arguments.getDesc().size;
	ASSERT_MSG_RETURN_VOID(byte_offset % sizeof(uint32_t) == 0 && byte_offset <= size && sizeof(D3D12_DRAW_INDEXED_ARGUMENTS) <= size - byte_offset,
		"Invalid indexed indirect arguments range");
	if (!context_.hasDescriptorBindingFailure())
	{
		flushBarriers();
		command_list_->ExecuteIndirect(getRenderDevice().getDrawIndexedCommandSignature(), 1,
			static_cast<const D3D12Buffer&>(arguments).getResource(), byte_offset, nullptr, 0);
#ifndef BOREAL_DEPLOY
		++draw_call_count_;
#endif
	}
}

void D3D12CommandList::drawIndexedGeometryIndirect(const IBuffer& arguments, uint32_t draw_count, size_t range_offset)
{
	if (access_tracker_) access_tracker_->buffer(const_cast<IBuffer&>(arguments), EResourceState::kIndirectArgument);
	ASSERT_MSG_RETURN_VOID(is_recording_ && context_.graphicsBound() && context_.indirectSignature(),
		"Indexed geometry draws require a graphics pipeline with an indirect command signature");
	const size_t size = arguments.getDesc().size;
	ASSERT_MSG_RETURN_VOID(range_offset % sizeof(uint32_t) == 0 && range_offset <= size &&
		static_cast<size_t>(draw_count) + 1 <= (size - range_offset) / sizeof(IndexedGeometryDraw), "Invalid indexed geometry command range");
	if (!context_.hasDescriptorBindingFailure() && draw_count != 0)
	{
		ID3D12Resource* buffer = static_cast<const D3D12Buffer&>(arguments).getResource();
		const size_t arguments_offset = range_offset + sizeof(IndexedGeometryDraw);
		flushBarriers();
		command_list_->ExecuteIndirect(context_.indirectSignature(), draw_count, buffer, arguments_offset, buffer, range_offset);
#ifndef BOREAL_DEPLOY
		draw_call_count_ += draw_count;
#endif
	}
}


void D3D12CommandList::drawInstanced(uint32_t vertex_count_per_instance, uint32_t instance_count,
	uint32_t start_vertex_location, uint32_t start_instance_location)
{
	ASSERT_MSG_RETURN_VOID(is_recording_ && context_.graphicsBound(), "Draw requires a bound graphics pipeline");
	if (!context_.hasDescriptorBindingFailure())
	{
		flushBarriers();
		command_list_->DrawInstanced(vertex_count_per_instance, instance_count, start_vertex_location, start_instance_location);
#ifndef BOREAL_DEPLOY
		recordDrawStats(vertex_count_per_instance, instance_count);
#endif
	}
}


void D3D12CommandList::drawIndexedInstanced(uint32_t index_count_per_instance, uint32_t instance_count,
	uint32_t start_index_location, int32_t base_vertex_location, uint32_t start_instance_location)
{
	ASSERT_MSG_RETURN_VOID(is_recording_ && context_.graphicsBound(), "Draw requires a bound graphics pipeline");
	if (!context_.hasDescriptorBindingFailure())
	{
		flushBarriers();
		command_list_->DrawIndexedInstanced(index_count_per_instance, instance_count,
			start_index_location, base_vertex_location, start_instance_location);
#ifndef BOREAL_DEPLOY
		recordDrawStats(index_count_per_instance, instance_count);
#endif
	}
}


void D3D12CommandList::dispatch(uint32_t group_count_x, uint32_t group_count_y, uint32_t group_count_z)
{
	ASSERT_MSG_RETURN_VOID(is_recording_ && context_.computeBound(), "Dispatch requires a bound compute pipeline");
	if (!context_.hasDescriptorBindingFailure())
	{
		flushBarriers();
		command_list_->Dispatch(group_count_x, group_count_y, group_count_z);
		if (access_tracker_) access_tracker_->dispatched();
#ifndef BOREAL_DEPLOY
		++compute_dispatch_count_;
#endif
	}
}


void D3D12CommandList::dispatchIndirect(IBuffer& arguments, size_t byte_offset)
{
	ASSERT_MSG_RETURN_VOID(is_recording_ && context_.computeBound(), "Indirect dispatch requires a bound compute pipeline");
	const size_t size = arguments.getDesc().size;
	ASSERT_MSG_RETURN_VOID(byte_offset % sizeof(uint32_t) == 0 && byte_offset <= size && sizeof(D3D12_DISPATCH_ARGUMENTS) <= size - byte_offset,
		"Invalid indirect dispatch arguments range");
	if (access_tracker_) access_tracker_->buffer(arguments, EResourceState::kIndirectArgument);
	if (!context_.hasDescriptorBindingFailure())
	{
		flushBarriers();
		command_list_->ExecuteIndirect(getRenderDevice().getDispatchCommandSignature(), 1,
			static_cast<D3D12Buffer&>(arguments).getResource(), byte_offset, nullptr, 0);
		if (access_tracker_) access_tracker_->dispatched();
#ifndef BOREAL_DEPLOY
		++compute_dispatch_count_;
#endif
	}
}


// Constructor / Destructor --------------------------------------------------

D3D12CommandList::~D3D12CommandList()
{
	upload_resources_.clear();
#ifdef BOREAL_PROFILING
	D3D12_SAFE_RELEASE(timestamp_heap_);
#endif
	D3D12_SAFE_RELEASE(command_list_);
	D3D12_SAFE_RELEASE(command_allocator_);
}


D3D12CommandList::D3D12CommandList(
	IRenderDevice& render_device,
	ECommandListType type,
	ID3D12GraphicsCommandList* command_list,
	ID3D12CommandAllocator* command_allocator)
	: ICommandList(render_device, type)
	, command_list_(command_list)
	, command_allocator_(command_allocator)
	, upload_allocator_(render_device.getResourceManager())
	, state_tracker_(static_cast<D3D12RenderDevice&>(render_device), *command_list, type)
{}


// Helpers -------------------------------------------------------------------

D3D12RenderDevice& D3D12CommandList::getRenderDevice()
{
	return static_cast<D3D12RenderDevice&>(render_device_);
}


void D3D12CommandList::recordDescriptorTableUsage(FenceValue fence_value)
{
	context_.descriptors().retire(*getRenderDevice().getCbvSrvUavDescriptorHeap(), type_, fence_value);
}


#ifndef BOREAL_DEPLOY
void D3D12CommandList::recordDrawStats(uint32_t element_count_per_instance, uint32_t instance_count)
{
	++draw_call_count_;
	if (triangle_list_)
	{
		triangle_count_ += static_cast<int64_t>(element_count_per_instance / 3) * instance_count;
	}
}
#endif


#ifdef BOREAL_PROFILING
void D3D12CommandList::initGpuTimestamps()
{
	D3D12RenderDevice& device = getRenderDevice();
	if (type_ == ECommandListType::kCopy)
	{
		D3D12_FEATURE_DATA_D3D12_OPTIONS3 options = {};
		D3D12_ASSERT_RETURN_VOID(device.getD3D12Device()->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS3, &options, sizeof(options)));
		if (!options.CopyQueueTimestampQueriesSupported)
		{
			return;
		}
	}

	ID3D12CommandQueue* const queues[] = { device.getDirectCommandQueue(), device.getComputeCommandQueue(), device.getCopyCommandQueue() };
	D3D12_ASSERT_RETURN_VOID(queues[static_cast<size_t>(type_)]->GetTimestampFrequency(&timestamp_frequency_));
	ASSERT_MSG_RETURN_VOID(timestamp_frequency_ > 0, "Command queue returned zero timestamp frequency");

	D3D12_QUERY_HEAP_DESC query_desc = {};
	query_desc.Type = type_ == ECommandListType::kCopy ? D3D12_QUERY_HEAP_TYPE_COPY_QUEUE_TIMESTAMP : D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
	query_desc.Count = kMaxTimeQueries * kTimestampsPerQuery;
	Microsoft::WRL::ComPtr<ID3D12QueryHeap> query_heap;
	D3D12_ASSERT_RETURN_VOID(device.getD3D12Device()->CreateQueryHeap(&query_desc, IID_PPV_ARGS(&query_heap)));

	D3D12_RESOURCE_DESC readback_desc = {};
	readback_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	readback_desc.Width = query_desc.Count * sizeof(uint64_t);
	readback_desc.Height = 1;
	readback_desc.DepthOrArraySize = 1;
	readback_desc.MipLevels = 1;
	readback_desc.SampleDesc.Count = 1;
	readback_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	if (!device.allocateResource(timestamp_readback_, D3D12_HEAP_TYPE_READBACK, readback_desc, D3D12_RESOURCE_STATE_COPY_DEST))
	{
		return;
	}
	timestamp_heap_ = query_heap.Detach();
}


void D3D12CommandList::collectTimestamps(const core::GpuQueueTiming& queue_timing)
{
	if (!has_timestamp_result_)
	{
		return;
	}
	has_timestamp_result_ = false;

	const size_t timestamp_count = time_query_count_ * kTimestampsPerQuery;
	void* data = nullptr;
	const D3D12_RANGE read_range = { 0, timestamp_count * sizeof(uint64_t) };
	const HRESULT result = timestamp_readback_->Map(0, &read_range, &data);
	if (FAILED(result))
	{
		GpuCommandListProfiler::collect(*this, queue_timing, {}, 0);
		D3D12_ASSERT(result, "Map timestamp readback");
		return;
	}
	const std::span<const uint64_t> timestamps(static_cast<const uint64_t*>(data), timestamp_count);
	if (collect_gpu_work_ && timestamp_count >= kTimestampsPerQuery && timestamps[1] >= timestamps[0] && timestamp_frequency_ != 0)
	{
		// The command list's automatic zone reserves the first timestamp pair.
		const double microseconds = 1'000'000.0 * static_cast<double>(timestamps[1] - timestamps[0]) / timestamp_frequency_;
		getRenderDevice().recordGpuWork(type_, static_cast<uint64_t>(microseconds));
	}
	GpuCommandListProfiler::collect(*this, queue_timing, timestamps, timestamp_frequency_);
	const D3D12_RANGE written_range = { 0, 0 };
	timestamp_readback_->Unmap(0, &written_range);
}
#endif


void D3D12CommandList::setGpuDebugName()
{
	SET_D3D12_RESOURCE_DEBUG_NAME(command_list_, getName());
	SET_D3D12_RESOURCE_DEBUG_NAME(command_allocator_, ("CommandAllocator_" + getName()).c_str());
}


}  // namespace render
