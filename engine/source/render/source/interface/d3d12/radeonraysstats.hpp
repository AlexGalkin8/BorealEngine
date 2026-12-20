#pragma once

#ifndef BOREAL_DEPLOY
#include <engine/render/interface/common.h>
#include <engine/render/raytracestats.h>

#include <array>
#include <optional>


namespace render {

class D3D12CommandList;
class D3D12RenderDevice;
class IBuffer;
class IPipelineState;


class RadeonRaysStats final
{
public:
	explicit RadeonRaysStats(D3D12RenderDevice& device);
	~RadeonRaysStats();

	RadeonRaysStats(const RadeonRaysStats&) = delete;
	RadeonRaysStats& operator=(const RadeonRaysStats&) = delete;

	void beginFrame(bool enabled, uint64_t frame, bool sample_traversal);
	bool prepareTrace(D3D12CommandList& commands);
	void bindTraversalCounters(D3D12CommandList& commands, uint32_t root_index);
	void countRays(D3D12CommandList& commands, IBuffer& rays, IBuffer& hits, uint32_t count, bool closest_hit,
		ERayTraceStage stage, uint32_t first_ray, IBuffer* csm_results);
	void finishFrame();
	void recordSubmission(FenceValue fence);

	const std::optional<RayTraceStats>& getStats() const { return latest_; }
	BvhMemoryStats getBufferMemory(const IBuffer& buffer) const;

private:
	void collectStats();

	struct Readback
	{
		IBuffer* buffer = nullptr;
		FenceValue fence = 0;
		RayTraceStats stats;
	};

	D3D12RenderDevice& device_;
	std::array<Readback, kBackBufferCount> readbacks_{};
	std::optional<RayTraceStats> latest_;
	Readback* active_ = nullptr;
	IBuffer* counters_ = nullptr;
	IPipelineState* pipeline_ = nullptr;
	bool pipeline_attempted_ = false;
	bool written_ = false;
	bool sample_traversal_ = false;
};

}  // namespace render
#endif
