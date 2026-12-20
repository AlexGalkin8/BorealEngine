#pragma once

#include <engine/math/matrix.h>
#include <engine/render/raytracestats.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>

namespace math { struct AABB; }


namespace render {

class IBuffer;
class ICommandList;
class IRenderDevice;

struct RadeonRaysInstance
{
	IBuffer* geometry;
	math::Matrix4x4 world;
	uint32_t triangle_count = 0;
	size_t geometry_offset = 0;
};

struct RadeonRaysInstanceHitRemap
{
	uint32_t first_triangle;
	uint32_t triangle_count;
	uint32_t mirrored;
	uint32_t uses_primitive_remap = 0;
};

struct RadeonRaysSurfaceUpdate
{
	const IBuffer* vertex_buffer;
	uint32_t vertex_stride;
	uint32_t surface_offset;
	uint32_t instance;
};

struct RadeonRaysSurfaceUpdates
{
	IBuffer& vertices;
	IBuffer& triangles;
	IBuffer& materials;
	std::span<const RadeonRaysSurfaceUpdate> draws;
};


class D3D12RadeonRays final
{
public:
	static std::unique_ptr<D3D12RadeonRays> create(IRenderDevice& render_device);

	bool getBuildSizes(IBuffer& vertices, IBuffer& indices, uint32_t vertex_count, uint32_t triangle_count,
		size_t& result, size_t& scratch) const;

	bool build(ICommandList& commands, IBuffer& vertices, IBuffer& indices, uint32_t vertex_count, uint32_t triangle_count,
		IBuffer& result, IBuffer& scratch, size_t result_offset = 0);
	bool copyGeometry(ICommandList& commands, IBuffer& source, size_t source_offset, IBuffer& destination, size_t destination_offset, size_t size);
	// Returns the registered node buffer. Keep the input alive until conversion completes.
	IBuffer* buildWideBvh(ICommandList& commands, IBuffer& geometry, uint32_t triangle_count, uint32_t leaf_triangles = 1);
	bool supportsInstancing() const;
	static bool canBuildSharedScene(size_t instance_count, uint32_t max_triangles_per_blas);
	bool getSceneBuildSizes(uint32_t instance_count, size_t& result, size_t& scratch) const;
	// Shared wide builds restructure the temporary binary arena in place. It must not back another scene.
	bool buildScene(ICommandList& commands, std::span<const RadeonRaysInstance> instances, IBuffer& result, IBuffer& scratch,
		IBuffer& hit_remap, IBuffer* primitive_remap = nullptr, uint32_t first_world_instance = UINT32_MAX);
	// The local instances must reference the same BLAS in the same order as the current wide scene.
	bool updateWideScene(ICommandList& commands, IBuffer& scene, std::span<const RadeonRaysInstance> local_instances,
		std::span<const RadeonRaysInstanceHitRemap> remap, const RadeonRaysSurfaceUpdates* surfaces = nullptr);
	// Release after the direct queue has finished using the scene, including partially recorded builds.
	void releaseScene(IBuffer& result);
	bool trace(ICommandList& commands, IBuffer& geometry, IBuffer& rays, IBuffer& hits, uint32_t ray_count,
		bool closest_hit, ERayTraceStage stage, uint32_t second_ray_count = 0, uint32_t first_ray = 0,
		ERayTraceStage second_stage = ERayTraceStage::kSpecularPrimary, IBuffer* csm_results = nullptr);
	void setCompactionMode(ERayCompactionMode mode);
	void setSortingMode(ERaySortingMode mode);
	void setPruneWidePending(bool enabled);
	void setSortingBounds(const math::AABB& bounds);
#ifndef BOREAL_DEPLOY
	void beginStats(bool enabled, uint64_t frame, bool sample_traversal = false);
	void finishStats();
	const std::optional<RayTraceStats>& getStats() const;
	BvhMemoryStats getBufferMemory(const IBuffer& buffer) const;
	void fillBvhStats(IBuffer& geometry, BvhStats& stats) const;
#endif
	void recordSubmission(uint64_t fence);

	~D3D12RadeonRays();

private:
	struct Impl;
	explicit D3D12RadeonRays(std::unique_ptr<Impl> impl);

private:
	std::unique_ptr<Impl> impl_;
};

}  // namespace render
