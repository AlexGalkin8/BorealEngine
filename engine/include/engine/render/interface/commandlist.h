#pragma once

#include "common.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <initializer_list>
#include <span>


namespace render {
class ITexture;
class IBuffer;
class IPipelineState;
class ISwapChain;
class IRenderDevice;
class GpuCommandListProfiler;
}  // namespace render


namespace render {

struct DescriptorResource
{
	enum class EResourceType { kTexture, kBuffer };
	enum class EViewType { kSRV, kCBV, kUAV };

	EResourceType resource_type;
	EViewType     view_type = EViewType::kSRV;

	union
	{
		const ITexture* texture;
		const IBuffer* buffer;
	};
	uint32_t mip_level = 0;
	uint32_t first_buffer_element = 0;
	uint32_t buffer_element_count = 0;

	static DescriptorResource textureSRV(const ITexture* t)
	{
		DescriptorResource r;
		r.resource_type = EResourceType::kTexture;
		r.view_type = EViewType::kSRV;
		r.texture = t;
		return r;
	}

	static DescriptorResource textureUAV(const ITexture& texture, uint32_t mip_level = 0)
	{
		DescriptorResource resource;
		resource.resource_type = EResourceType::kTexture;
		resource.view_type = EViewType::kUAV;
		resource.texture = &texture;
		resource.mip_level = mip_level;
		return resource;
	}

	static DescriptorResource bufferSRV(const IBuffer* b, uint32_t first_element = 0, uint32_t element_count = 0)
	{
		DescriptorResource r;
		r.resource_type = EResourceType::kBuffer;
		r.view_type = EViewType::kSRV;
		r.buffer = b;
		r.first_buffer_element = first_element;
		r.buffer_element_count = element_count;
		return r;
	}

	static DescriptorResource bufferCBV(const IBuffer* b)
	{
		DescriptorResource r;
		r.resource_type = EResourceType::kBuffer;
		r.view_type = EViewType::kCBV;
		r.buffer = b;
		return r;
	}

	static DescriptorResource bufferUAV(const IBuffer* b, uint32_t first_element = 0, uint32_t element_count = 0)
	{
		DescriptorResource r;
		r.resource_type = EResourceType::kBuffer;
		r.view_type = EViewType::kUAV;
		r.buffer = b;
		r.first_buffer_element = first_element;
		r.buffer_element_count = element_count;
		return r;
	}
};


enum class EResourceState
{
	kCommon = 0,
	kRenderTarget,
	kPresent,
	kCopyDest,
	kCopySrc,
	kGenericRead,
	kDepthWrite,
	kDepthRead,
	kShaderResource,
	kUnorderedAccess,
	kIndirectArgument,
	kShaderResourceIndirectArgument,
};


#ifdef BOREAL_PROFILING
inline constexpr uint32_t kMaxTimeQueries = 64;

struct TimeQuery
{
	static constexpr uint32_t kInvalidIndex = UINT32_MAX;
	uint32_t index = kInvalidIndex;

	bool isValid() const { return index != kInvalidIndex; }
};
#endif


struct UploadAllocation
{
	const IBuffer* buffer = nullptr;
	std::byte* data = nullptr;
	size_t offset = 0;
	size_t size = 0;

	bool isValid() const { return buffer != nullptr; }
};

struct IndexedGeometryArguments
{
	uint32_t words[8];
};

struct IndexedGeometryDraw
{
	IndexedGeometryArguments geometry;
	uint32_t draw_index;
	uint32_t index_count;
	uint32_t instance_count;
	uint32_t first_index;
	int32_t base_vertex;
	uint32_t first_instance;
};

// Optional recording policy for resources bound dynamically inside a pass.
// Native extensions declare the accesses not visible through descriptor tables.
class ICommandAccessTracker
{
public:
	virtual void descriptors(std::span<const DescriptorResource> resources) = 0;
	virtual void texture(ITexture& texture, EResourceState state, bool clear_depth = false) = 0;
	// Native ray dispatches bind read-only inputs through UAV views.
	virtual void buffer(IBuffer& buffer, EResourceState state, bool read_only_uav = false) = 0;
	virtual void dispatched() = 0;

protected:
	~ICommandAccessTracker() = default;
};


class ICommandList : public internal::RenderObject
{
public:
	void setAccessTracker(ICommandAccessTracker* tracker) { access_tracker_ = tracker; }
	ICommandAccessTracker* getAccessTracker() const { return access_tracker_; }

	void setFullscreenViewport(const ITexture& target);

#ifdef BOREAL_PROFILING
	// Query handles are valid only for the current recording of this command list.
	virtual TimeQuery beginTimeQuery() = 0;
	virtual void endTimeQuery(TimeQuery query) = 0;
#endif
#ifndef BOREAL_DEPLOY
	virtual void beginDebugGroup(const char* name) = 0;
	virtual void endDebugGroup() = 0;
#endif

	// All queues, whole textures. Execute producer batches before consumers. Declare the first use before accessing the texture.
	// Repeated state requests are redundant. UAV ordering still needs an explicit UAV barrier.
	virtual void requireTextureStates(std::span<ITexture* const> textures, EResourceState state) = 0;
	void requireTextureState(ITexture& texture, EResourceState state)
	{
		ITexture* target = &texture;
		requireTextureStates({ &target, 1 }, state);
	}

	// All queues, DEFAULT buffers. Cross-queue dependencies follow execution order. Declare the first access before use.
	// Transitions are batched until a consuming command or list close.
	virtual void requireBufferState(IBuffer& buffer, EResourceState state) = 0;

	// Resource barriers
	virtual void transitionTexture(ITexture& texture, EResourceState from, EResourceState to) = 0;
	virtual void transitionTextures(std::span<ITexture* const> textures, EResourceState from, EResourceState to) = 0;
	virtual void transitionBuffer(IBuffer& buffer, EResourceState from, EResourceState to) = 0;
	virtual void bufferUavBarrier(const IBuffer& buffer) = 0;
	virtual void textureUavBarrier(const ITexture& texture) = 0;

	// The byte offset is aligned to a power of two. Write the returned range before submitting this list.
	// The buffer stays alive for this recording and its GPU execution. Bind its raw SRV with the returned byte offset.
	virtual UploadAllocation allocateUpload(size_t size, size_t alignment = 4) = 0;
	// Upload a new GPU buffer in Common. Copy lists require a queue join before the first direct use.
	virtual bool uploadBuffer(IBuffer& buffer, const void* data, size_t size) = 0;
	// The source must be in CopySrc. The destination is a CPU readback buffer.
	virtual void copyBufferToReadback(const IBuffer& source, IBuffer& destination, size_t size, size_t source_offset = 0) = 0;

	// Output
	virtual void setRenderTarget(ITexture& render_target, ITexture* depth_stencil = nullptr) = 0;
	virtual void setRenderTargets(std::initializer_list<ITexture*> render_targets, ITexture* depth_stencil = nullptr, uint32_t array_slice = 0) = 0;
	virtual void setDepthStencil(ITexture& depth_stencil, uint32_t array_slice = 0) = 0;
	// Clears a typed uint UAV and orders the clear before subsequent UAV accesses.
	virtual bool clearBufferUavUint(IBuffer& buffer, uint32_t value) = 0;
	virtual void clearRenderTarget(ITexture& render_target, float r, float g, float b, float a, uint32_t array_slice = 0) = 0;
	virtual void clearDepthStencil(ITexture& depth_stencil, float depth = 1.0f, uint8_t stencil = 0, uint32_t array_slice = 0) = 0;

	virtual void setViewport(float x, float y, float width, float height) = 0;
	virtual void setScissorRect(int32_t left, int32_t top, int32_t right, int32_t bottom) = 0;

	// Pipeline
	virtual void setPipelineState(IPipelineState& pipeline_state) = 0;
	virtual void setPrimitiveTopology(EPrimitiveTopology topology) = 0;
	virtual void setGraphicsRoot32BitConstants(uint32_t root_parameter_index, uint32_t num_32bit_values,
		const void* data, uint32_t dest_offset_32bit_values = 0) = 0;
	virtual void setComputeRoot32BitConstants(uint32_t root_parameter_index, uint32_t num_32bit_values,
		const void* data, uint32_t dest_offset_32bit_values = 0) = 0;
	virtual void setComputeRootConstantBuffer(uint32_t root_parameter_index, const UploadAllocation& constants) = 0;
	void setDescriptorSet(uint32_t root_parameter_index, std::initializer_list<DescriptorResource> resources)
	{
		setDescriptorSet(root_parameter_index, std::span<const DescriptorResource>(resources.begin(), resources.size()));
	}
	virtual void setDescriptorSet(uint32_t root_parameter_index, std::span<const DescriptorResource> resources) = 0;
	virtual bool hasDescriptorBindingFailure() const = 0;

	// Input
	virtual void setVertexBuffer(const IBuffer& buffer, uint32_t stride, uint32_t offset = 0) = 0;
	virtual void setIndexBuffer(const IBuffer& buffer, uint32_t offset = 0) = 0;
	virtual IndexedGeometryArguments getIndexedGeometryArguments(const IBuffer& vertices, uint32_t stride, const IBuffer& indices) const = 0;

	// Draw
	virtual void draw(uint32_t vertex_count, uint32_t vertex_start_offset) = 0;
	virtual void drawIndexed(uint32_t index_count, uint32_t start_index_location, int32_t base_vertex_location) = 0;
	virtual void drawIndexedIndirect(const IBuffer& arguments, size_t byte_offset) = 0;
	// The record at range_offset holds the GPU count in its first word, followed by draw records.
	virtual void drawIndexedGeometryIndirect(const IBuffer& arguments, uint32_t draw_count, size_t range_offset = 0) = 0;
	virtual void drawInstanced(uint32_t vertex_count_per_instance, uint32_t instance_count,
		uint32_t start_vertex_location, uint32_t start_instance_location) = 0;
	virtual void drawIndexedInstanced(uint32_t index_count_per_instance, uint32_t instance_count,
		uint32_t start_index_location, int32_t base_vertex_location, uint32_t start_instance_location) = 0;

	virtual void dispatch(uint32_t group_count_x, uint32_t group_count_y, uint32_t group_count_z) = 0;

	virtual ~ICommandList();

protected:
	ICommandList(IRenderDevice& render_device, ECommandListType type);

protected:
	ICommandAccessTracker* access_tracker_ = nullptr;
	IRenderDevice& render_device_;
	bool is_recording_;
	ECommandListType type_;

#ifdef BOREAL_PROFILING
private:
	friend class GpuCommandListProfiler;
	std::unique_ptr<GpuCommandListProfiler> gpu_profiler_;
#endif
};

}  // namespace render
