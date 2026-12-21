#pragma once

#include <engine/render/interface/raytracing.h>

#include <memory>


namespace render {

class IRenderDevice;


class D3D12RadeonRays final : public IRayTracing, public IBvhOptimization, public IRayScheduling
{
public:
	static std::unique_ptr<D3D12RadeonRays> create(IRenderDevice& render_device);
	~D3D12RadeonRays() override;

	RayTracingCapabilities getCapabilities() const override;
	IBvhOptimization* getBvhOptimization() override { return this; }
	IRayScheduling* getRayScheduling() override { return this; }

	bool getBLASBuildSizes(IBuffer& vertices, IBuffer& indices, uint32_t vertex_count, uint32_t triangle_count,
		size_t& result, size_t& scratch) const override;
	bool buildBLAS(ICommandList& commands, IBuffer& vertices, IBuffer& indices, uint32_t vertex_count, uint32_t triangle_count,
		IBuffer& result, IBuffer& scratch, size_t result_offset = 0) override;
	IBuffer* optimizeBLAS(ICommandList& commands, IBuffer& geometry, uint32_t triangle_count, uint32_t leaf_triangles) override;
	std::optional<SharedBLASLayout> getSharedBLASLayout(size_t instance_count, uint32_t max_triangles_per_blas) const override;
	bool getTLASBuildSizes(uint32_t instance_count, size_t& result, size_t& scratch) const override;
	bool buildTLAS(ICommandList& commands, std::span<const RayTracingInstance> instances, IBuffer& result, IBuffer& scratch,
		IBuffer& hit_remap, IBuffer* primitive_remap = nullptr, uint32_t first_world_instance = UINT32_MAX) override;
	bool updateTLAS(ICommandList& commands, IBuffer& scene, std::span<const RayTracingInstance> local_instances,
		std::span<const RayTracingInstanceHitRemap> remap, const RayTracingSurfaceUpdates* surfaces = nullptr) override;
	void releaseScene(IBuffer& result) override;

	bool traceClosestHit(ICommandList& commands, const RayTraceBatch& batch) override;
	bool traceAnyHit(ICommandList& commands, const RayTraceBatch& batch) override;
	void recordSubmission(uint64_t fence) override;

	void setCompactionMode(ERayCompactionMode mode) override;
	void setSortingMode(ERaySortingMode mode) override;
	void setSortingBounds(const math::AABB& bounds) override;

#ifndef BOREAL_DEPLOY
	void beginStats(bool enabled, uint64_t frame, bool sample_traversal = false) override;
	void finishStats() override;
	const std::optional<RayTraceStats>& getStats() const override;
	BvhMemoryStats getBufferMemory(const IBuffer& buffer) const override;
	void fillBvhStats(IBuffer& geometry, BvhStats& stats) const override;
#endif

	bool copyGeometry(ICommandList& commands, IBuffer& source, size_t source_offset, IBuffer& destination, size_t destination_offset, size_t size);

private:
	struct Impl;
	explicit D3D12RadeonRays(std::unique_ptr<Impl> impl);
	bool trace(ICommandList& commands, const RayTraceBatch& batch, bool closest_hit);

	std::unique_ptr<Impl> impl_;
};

}  // namespace render
