#pragma once

#ifndef BOREAL_DEPLOY
#include <engine/render/interface/gpuresourcemanager.h>
#include <engine/render/raytracestats.h>

#include <array>
#include <optional>


namespace render {

class D3D12CommandList;
class D3D12RenderDevice;
class IPipelineState;
struct RayTraceBatch;


class RadeonRaysStats final
{
public:
	explicit RadeonRaysStats(D3D12RenderDevice& device);

	RadeonRaysStats(const RadeonRaysStats&) = delete;
	RadeonRaysStats& operator=(const RadeonRaysStats&) = delete;

	void beginFrame(bool enabled, uint64_t frame, bool sample_traversal);
	bool prepareTrace(D3D12CommandList& commands);
	void bindTraversalCounters(D3D12CommandList& commands, uint32_t root_index);
	void countBatch(D3D12CommandList& commands, const RayTraceBatch& batch, bool closest_hit);
	void finishFrame();
	void recordSubmission(FenceValue fence);

	const std::optional<RayTraceStats>& getStats() const { return latest_; }
	BvhMemoryStats getBufferMemory(const IBuffer& buffer) const;

private:
	void collectStats();
	void countRays(D3D12CommandList& commands, IBuffer& rays, IBuffer& hits, uint32_t count, bool closest_hit,
		ERayTraceStage stage, uint32_t first_ray, IBuffer* csm_results);

	struct Readback
	{
		UniqueBuffer buffer;
		FenceValue fence = 0;
		RayTraceStats stats;
	};

	D3D12RenderDevice& device_;
	std::array<Readback, kBackBufferCount> readbacks_{};
	std::optional<RayTraceStats> latest_;
	Readback* active_ = nullptr;
	UniqueBuffer counters_;
	IPipelineState* pipeline_ = nullptr;
	bool pipeline_attempted_ = false;
	bool written_ = false;
	bool sample_traversal_ = false;
};

}  // namespace render
#endif
