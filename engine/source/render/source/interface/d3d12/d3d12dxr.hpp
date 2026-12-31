#pragma once

#include "d3d12dxracceleration.hpp"
#include "radeonraysstats.hpp"

#include <string>


namespace render {

class IPipelineState;


class D3D12Dxr final : public IRayTracing
{
public:
	static std::unique_ptr<D3D12Dxr> create(IRenderDevice& render_device, std::string& failure);
	~D3D12Dxr() override;

	RayTracingCapabilities getCapabilities() const override { return { true, true, D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT }; }
	bool getBLASBuildSizes(IBuffer& vertices, IBuffer& indices, uint32_t vertex_count, uint32_t triangle_count,
		size_t& result, size_t& scratch) const override;
	bool buildBLAS(ICommandList& commands, IBuffer& vertices, IBuffer& indices, uint32_t vertex_count, uint32_t triangle_count,
		IBuffer& result, IBuffer& scratch, size_t result_offset = 0) override;
	bool getTLASBuildSizes(uint32_t instance_count, size_t& result, size_t& scratch) const override;
	bool buildTLAS(ICommandList& commands, std::span<const RayTracingInstance> instances, IBuffer& result, IBuffer& scratch,
		IBuffer& hit_remap, IBuffer* primitive_remap = nullptr, uint32_t first_world_instance = UINT32_MAX) override;
	bool updateTLAS(ICommandList& commands, IBuffer& scene, std::span<const RayTracingInstance> instances,
		std::span<const RayTracingInstanceHitRemap> remap, const RayTracingSurfaceUpdates* surfaces = nullptr) override;
	void releaseScene(IBuffer& scene) override;

	bool traceClosestHit(ICommandList& commands, const RayTraceBatch& batch) override;
	bool traceAnyHit(ICommandList& commands, const RayTraceBatch& batch) override;
	void recordSubmission(FenceValue fence) override;

#ifndef BOREAL_DEPLOY
	void beginStats(bool enabled, uint64_t frame, bool sample_traversal = false) override;
	void finishStats() override;
	const std::optional<RayTraceStats>& getStats() const override;
	BvhMemoryStats getBufferMemory(const IBuffer& buffer) const override;
	void fillBvhStats(IBuffer& geometry, BvhStats& stats) const override;
#endif

private:
	D3D12Dxr(D3D12RenderDevice& device, IPipelineState& visibility, IPipelineState& closest, IPipelineState& surface_update);
	bool trace(ICommandList& commands, const RayTraceBatch& batch, bool closest);

private:
	D3D12RenderDevice& device_;
	IPipelineState& visibility_;
	IPipelineState& closest_;
	IPipelineState& surface_update_;
	D3D12DxrAcceleration acceleration_;
#ifndef BOREAL_DEPLOY
	RadeonRaysStats counters_;
	FenceValue last_submission_ = 0;
#endif
};

}  // namespace render
