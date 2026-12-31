#pragma once

#include "d3d12resource.hpp"
#include "d3d12resourcestatetracker.hpp"

#include "interface/commandlist.h"
#include "interface/fence.hpp"
#include "interface/resourcelayoutstate.hpp"
#include "d3d12commandcontext.hpp"
#include "d3d12uploadallocator.hpp"

#include <bitset>
#include <memory>
#include <initializer_list>
#include <vector>


struct ID3D12CommandAllocator;
struct ID3D12GraphicsCommandList;
struct ID3D12CommandQueue;
struct ID3D12RootSignature;
struct ID3D12QueryHeap;
struct ID3D12Resource;

namespace core {
class IProfiler;
struct GpuQueueTiming;
}  // namespace core

namespace render {
class IRenderDevice;
class D3D12RenderDevice;
class D3D12Texture;
}  // namespace render


namespace render {

class D3D12CommandList final : public ICommandList
{
	friend class ICommandList;
	friend class D3D12DescriptorContext;
	friend class D3D12CommandBatch;
	template<ECommandListType> friend class D3D12CommandQueue;
	template<ECommandListType> friend class D3D12CommandListPool;

public:
	static std::unique_ptr<D3D12CommandList> create(IRenderDevice& render_device, ECommandListType type);

	[[nodiscard]] bool beginRecording();
	[[nodiscard]] bool endRecording();
	void retainUploadResource(const D3D12Resource& resource);

	ECommandListType getType() const { return type_; }
	// Reacquire before native work if a cached pointer spans resource transitions.
	ID3D12GraphicsCommandList* getD3D12CommandList()
	{
		flushBarriers();
		return command_list_;
	}
	void flushBarriers() { state_tracker_.flushBarriers(); }
	void invalidateComputeBindings() { context_.invalidateComputeBindings(); }
	void restoreDescriptorHeap();

#ifdef BOREAL_PROFILING
	void setProfiler(core::IProfiler* profiler) { profiler_ = profiler; }
	TimeQuery beginTimeQuery() override;
	void endTimeQuery(TimeQuery query) override;
#endif
#ifndef BOREAL_DEPLOY
	void beginDebugGroup(const char* name) override;
	void endDebugGroup() override;
#endif

	// Resource barriers
	void requireTextureStates(std::span<ITexture* const> textures, EResourceState state) override;
	void transitionTexture(ITexture& texture, EResourceState from, EResourceState to) override;
	void transitionTextures(std::span<ITexture* const> textures, EResourceState from, EResourceState to) override;
	void requireBufferState(IBuffer& buffer, EResourceState state) override;
	void transitionBuffer(IBuffer& buffer, EResourceState from, EResourceState to) override;
	// Register native DXR reads and writes, including BLAS addresses referenced indirectly by a TLAS.
	void trackAccelerationStructure(const IBuffer& buffer);
	void bufferUavBarrier(const IBuffer& buffer) override;
	void textureUavBarrier(const ITexture& texture) override;

	UploadAllocation allocateUpload(size_t size, size_t alignment) override;
	UploadAllocation allocateTextureUpload(size_t size, bool batch_upload);
	bool uploadBuffer(IBuffer& buffer, const void* data, size_t size) override;
	void copyBufferToReadback(const IBuffer& source, IBuffer& destination, size_t size, size_t source_offset = 0) override;

	// Output
	void setRenderTarget(ITexture& render_target, ITexture* depth_stencil = nullptr) override;
	void setRenderTargets(std::initializer_list<ITexture*> render_targets, ITexture* depth_stencil = nullptr, uint32_t array_slice = 0) override;
	void setDepthStencil(ITexture& depth_stencil, uint32_t array_slice = 0) override;
	bool clearBufferUavUint(IBuffer& buffer, uint32_t value) override;
	void clearRenderTarget(ITexture& render_target, float r, float g, float b, float a, uint32_t array_slice = 0) override;
	void clearDepthStencil(ITexture& depth_stencil, float depth = 1.0f, uint8_t stencil = 0, uint32_t array_slice = 0) override;
	void setViewport(float x, float y, float width, float height) override;
	void setScissorRect(int32_t left, int32_t top, int32_t right, int32_t bottom) override;

	// Pipeline
	void setPipelineState(IPipelineState& pipeline_state) override;
	void setComputeRootConstantBuffer(uint32_t root_parameter_index, const UploadAllocation& constants) override;
	void setPrimitiveTopology(EPrimitiveTopology topology) override;
	void setGraphicsRoot32BitConstants(
		uint32_t root_parameter_index,
		uint32_t num_32bit_values,
		const void* data,
		uint32_t dest_offset_32bit_values = 0) override;

	void setComputeRoot32BitConstants(uint32_t root_parameter_index, uint32_t num_32bit_values,
		const void* data, uint32_t dest_offset_32bit_values = 0) override;
	using ICommandList::setDescriptorSet;
	void setDescriptorSet(uint32_t root_parameter_index, std::span<const DescriptorResource> resources) override;
	bool hasDescriptorBindingFailure() const override;

	// Input
	void setVertexBuffer(const IBuffer& buffer, uint32_t stride, uint32_t offset = 0) override;
	void setIndexBuffer(const IBuffer& buffer, uint32_t offset = 0) override;
	IndexedGeometryArguments getIndexedGeometryArguments(const IBuffer& vertices, uint32_t stride, const IBuffer& indices) const override;

	// Draw
	void draw(uint32_t vertex_count, uint32_t vertex_start_offset) override;
	void drawIndexed(uint32_t index_count, uint32_t start_index_location, int32_t base_vertex_location) override;
	void drawIndexedIndirect(const IBuffer& arguments, size_t byte_offset) override;
	void drawIndexedGeometryIndirect(const IBuffer& arguments, uint32_t draw_count, size_t range_offset = 0) override;
	void drawInstanced(
		uint32_t vertex_count_per_instance,
		uint32_t instance_count,
		uint32_t start_vertex_location,
		uint32_t start_instance_location) override;
	void drawIndexedInstanced(
		uint32_t index_count_per_instance,
		uint32_t instance_count,
		uint32_t start_index_location,
		int32_t base_vertex_location,
		uint32_t start_instance_location) override;

	void dispatch(uint32_t group_count_x, uint32_t group_count_y, uint32_t group_count_z) override;
	void dispatchIndirect(IBuffer& arguments, size_t byte_offset);

	~D3D12CommandList() override;

private:
	D3D12CommandList(
		IRenderDevice& render_device,
		ECommandListType type,
		ID3D12GraphicsCommandList* command_list,
		ID3D12CommandAllocator* command_allocator);

	D3D12RenderDevice& getRenderDevice();
	// Keep descriptor tables allocated until the fence for this submission completes.
	void recordDescriptorTableUsage(FenceValue fence_value);

#ifndef BOREAL_DEPLOY
	void recordDrawStats(uint32_t element_count_per_instance, uint32_t instance_count);
#endif
#ifdef BOREAL_PROFILING
	void initGpuTimestamps();
	void collectTimestamps(const core::GpuQueueTiming& queue_timing);
#endif

	void setGpuDebugName() override;

private:
	ID3D12GraphicsCommandList* command_list_;
	ID3D12CommandAllocator* command_allocator_;
	D3D12UploadAllocator upload_allocator_;
	D3D12ResourceStateTracker state_tracker_;
	std::vector<D3D12Resource> upload_resources_;
	D3D12CommandContext context_;

#ifndef BOREAL_DEPLOY
	bool triangle_list_ = false;
	int64_t draw_call_count_ = 0;
	int64_t triangle_count_ = 0;
	int64_t compute_dispatch_count_ = 0;
#endif

#ifdef BOREAL_PROFILING
	static constexpr uint32_t kTimestampsPerQuery = 2;
	ID3D12QueryHeap* timestamp_heap_ = nullptr;
	D3D12Resource timestamp_readback_;
	uint64_t timestamp_frequency_ = 0;
	uint32_t time_query_count_ = 0;
	std::bitset<kMaxTimeQueries> open_time_queries_;
	bool timestamp_init_attempted_ = false;
	bool has_timestamp_result_ = false;
	bool collect_gpu_work_ = false;
	core::IProfiler* profiler_ = nullptr;
#endif
};

}  // namespace render
