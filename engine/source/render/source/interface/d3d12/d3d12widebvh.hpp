#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>

#include <engine/render/raytracestats.h>


namespace render {

class D3D12CommandList;
class D3D12RenderDevice;
class GpuResourceManager;
class IBuffer;
class IPipelineState;

// GPU-resident wide hierarchy built from an immutable Radeon Rays flat BVH.
// Only the conversion dispatches read the binary source. The node buffer identifies the resulting scene.
class D3D12WideBvh final
{
public:
	static std::unique_ptr<D3D12WideBvh> create(D3D12RenderDevice& device, D3D12CommandList& commands,
		IBuffer& binary, uint32_t triangle_count, uint32_t leaf_triangles);
	~D3D12WideBvh();

	D3D12WideBvh(const D3D12WideBvh&) = delete;
	D3D12WideBvh& operator=(const D3D12WideBvh&) = delete;

	IBuffer& getNodes() const { return *children_; }
	const char* getName() const { return "Compressed BVH4"; }
	void trace(D3D12CommandList& commands, IBuffer& rays, IBuffer& hits, IBuffer& scratch, IBuffer* active_count,
		uint32_t ray_count, size_t ray_offset, size_t hit_offset, bool closest_hit, bool prune_pending);

#ifndef BOREAL_DEPLOY
	void recordSubmission(D3D12RenderDevice& device, uint64_t fence);
	void fillStats(BvhStats& stats) const;
#endif

private:
	explicit D3D12WideBvh(GpuResourceManager& resources);

	GpuResourceManager& resources_;
	IBuffer* children_ = nullptr;
	IBuffer* addresses_ = nullptr;
	IBuffer* counter_ = nullptr;
	IBuffer* triangles_ = nullptr;
	std::array<IPipelineState*, 4> trace_pipelines_{};
	std::array<IPipelineState*, 2> prune_pipelines_{};
#ifndef BOREAL_DEPLOY
	IBuffer* stats_readback_ = nullptr;
	uint64_t stats_fence_ = 0;
	BvhMemoryStats memory_;
	std::optional<uint32_t> node_count_;
	std::optional<uint32_t> leaf_count_;
	std::optional<uint32_t> record_count_;
#endif
};

}  // namespace render
