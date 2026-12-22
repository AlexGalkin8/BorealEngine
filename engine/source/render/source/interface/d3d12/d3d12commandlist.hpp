#pragma once

#include "d3d12resource.hpp"

#include "interface/commandlist.h"
#include "interface/fence.hpp"
#include "interface/resourcelayoutstate.hpp"
#include "d3d12descriptorheap.hpp"
#include "d3d12uploadallocator.hpp"

#include <array>
#include <bitset>
#include <memory>
#include <initializer_list>
#include <map>
#include <unordered_map>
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

#ifndef BOREAL_DEPLOY
struct BarrierStats
{
	int64_t transitions = 0;
	int64_t skipped = 0;
	int64_t batches = 0;
	int64_t corrections = 0;
	int64_t buffer_transitions = 0;
	int64_t buffer_skipped = 0;
	int64_t buffer_corrections = 0;
	int64_t uav = 0;
};
#endif


class D3D12CommandList final : public ICommandList
{
	friend class ICommandList;
	template<ECommandListType> friend class D3D12CommandQueue;
	template<ECommandListType> friend class D3D12CommandListPool;

public:
	static std::unique_ptr<D3D12CommandList> create(IRenderDevice& render_device, ECommandListType type);

	void beginRecording();
	void endRecording();
	void retainUploadResource(const D3D12Resource& resource);

	ECommandListType getType() const { return type_; }
	// Reacquire before native work if a cached pointer spans RHI transitions.
	ID3D12GraphicsCommandList* getD3D12CommandList()
	{
		flushBarriers();
		return command_list_;
	}
	void flushBarriers();
	void invalidateComputeBindings()
	{
		compute_root_signature_ = nullptr;
		compute_pipeline_bound_ = false;
	}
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

	~D3D12CommandList() override;

private:
	D3D12CommandList(
		IRenderDevice& render_device,
		ECommandListType type,
		ID3D12GraphicsCommandList* command_list,
		ID3D12CommandAllocator* command_allocator);

	struct TextureState
	{
		const D3D12Texture* texture;
		D3D12_RESOURCE_STATES initial;
		D3D12_RESOURCE_STATES current;
		bool automatic_entry;
	};

	TextureState& textureState(const D3D12Texture& texture, bool automatic_entry);
	struct BufferState
	{
		D3D12_RESOURCE_STATES initial;
		D3D12_RESOURCE_STATES current;
		bool automatic_entry;
	};

	void queueBarrier(const D3D12_RESOURCE_BARRIER& barrier);
	void queueBufferTransition(ID3D12Resource* resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after);
	void queueTextureTransition(const ITexture& texture, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after);
	void publishTextureStates(std::vector<D3D12_RESOURCE_BARRIER>& corrections, std::vector<const D3D12Texture*>& targets);
	void initializeTargets(const std::vector<const D3D12Texture*>& targets);

	D3D12RenderDevice& getRenderDevice();
	D3D12_GPU_DESCRIPTOR_HANDLE allocateDescriptorTable(std::span<const DescriptorResource> resources);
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
	FenceValue fence_value_;
	D3D12UploadAllocator upload_allocator_;
	std::array<D3D12_RESOURCE_BARRIER, 16> pending_barriers_;
	UINT pending_barrier_count_ = 0;
	std::unordered_map<ID3D12Resource*, BufferState> buffer_states_;
	std::vector<TextureState> texture_states_;
	std::vector<D3D12Resource> upload_resources_;
	std::vector<D3D12ShaderVisibleDescriptorHeap::Range> descriptor_tables_;
	static constexpr size_t kMaxCachedTextureDescriptors = 8;
	using TextureSrvTableKey = std::array<SIZE_T, kMaxCachedTextureDescriptors>;
	std::map<TextureSrvTableKey, D3D12_GPU_DESCRIPTOR_HANDLE> texture_srv_tables_;
	std::vector<const ITexture*> large_texture_srv_views_;
	D3D12_GPU_DESCRIPTOR_HANDLE large_texture_srv_table_{};
	ID3D12RootSignature* graphics_root_signature_ = nullptr;
	ID3D12CommandSignature* indexed_geometry_signature_ = nullptr;
	std::bitset<kMaxRootParameters> failed_descriptor_tables_;
	ID3D12RootSignature* compute_root_signature_ = nullptr;
	std::bitset<kMaxRootParameters> failed_compute_descriptor_tables_;
	bool compute_pipeline_bound_ = false;
	bool descriptor_exhaustion_logged_ = false;

#ifndef BOREAL_DEPLOY
	bool triangle_list_ = false;
	int64_t draw_call_count_ = 0;
	int64_t triangle_count_ = 0;
	int64_t compute_dispatch_count_ = 0;
	BarrierStats barrier_stats_;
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
