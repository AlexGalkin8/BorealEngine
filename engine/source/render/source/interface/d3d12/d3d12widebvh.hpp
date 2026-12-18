#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>


namespace render {

class D3D12CommandList;
class D3D12RenderDevice;
class GpuResourceManager;
class IBuffer;
class IPipelineState;

// GPU-resident wide hierarchy built from an immutable Radeon Rays flat BVH.
// The source remains alive until this hierarchy is retired by the scene fence.
class D3D12WideBvh final
{
public:
	static std::unique_ptr<D3D12WideBvh> create(D3D12RenderDevice& device, D3D12CommandList& commands,
		IBuffer& binary, uint32_t triangle_count, uint32_t width, bool compressed);
	~D3D12WideBvh();

	D3D12WideBvh(const D3D12WideBvh&) = delete;
	D3D12WideBvh& operator=(const D3D12WideBvh&) = delete;

	const char* getName() const { return compressed_ ? "Compressed BVH4" : width_ == 4 ? "BVH4" : "BVH8"; }
	void trace(D3D12CommandList& commands, IBuffer& rays, IBuffer& hits, IBuffer& scratch, IBuffer* active_count,
		uint32_t ray_count, size_t ray_offset, size_t hit_offset, bool closest_hit, bool prune_pending);

private:
	D3D12WideBvh(GpuResourceManager& resources, IBuffer& binary, uint32_t width, bool compressed);

	GpuResourceManager& resources_;
	IBuffer& binary_;
	uint32_t width_;
	bool compressed_;
	IBuffer* children_ = nullptr;
	IBuffer* addresses_ = nullptr;
	IBuffer* counter_ = nullptr;
	std::array<IPipelineState*, 4> trace_pipelines_{};
	std::array<IPipelineState*, 2> prune_pipelines_{};
};

}  // namespace render
