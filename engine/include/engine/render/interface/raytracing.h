#pragma once

#include <engine/math/matrix.h>
#include <engine/render/raytracestats.h>
#include <engine/render/raytracingbackend.h>

#include <array>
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


// Structured-buffer layout shared by ray generation, traversal and hit shading.
struct RayTracingRay
{
	std::array<float, 3> origin;
	float min_t;
	std::array<float, 3> direction;
	float max_t;
};

struct RayTracingHit
{
	std::array<float, 2> uv;
	uint32_t instance;
	uint32_t primitive;
};

static_assert(sizeof(RayTracingRay) == 32 && sizeof(RayTracingHit) == 16);
inline constexpr uint32_t kRayTracingMiss = UINT32_MAX;

struct RayTraceBatch
{
	IBuffer& geometry;
	IBuffer& rays;
	IBuffer& hits;
	uint32_t ray_count;
	ERayTraceStage stage;
	uint32_t first_ray = 0;
	// Optional second stage occupies the last second_ray_count entries of the same batch.
	uint32_t second_ray_count = 0;
	ERayTraceStage second_stage = ERayTraceStage::kSpecularPrimary;
	IBuffer* csm_results = nullptr;
};

struct RayTracingCapabilities
{
	bool instancing;
	bool hardware_accelerated;
	// Nonzero requires a native TLAS over persistent local BLAS, even for one static draw.
	size_t native_blas_alignment = 0;
};

struct RayTracingInstance
{
	IBuffer* geometry;
	math::Matrix4x4 world;
	uint32_t triangle_count = 0;
	size_t geometry_offset = 0;
};

struct RayTracingInstanceHitRemap
{
	uint32_t first_triangle;
	uint32_t triangle_count;
	uint32_t mirrored;
	uint32_t uses_primitive_remap = 0;
};

struct RayTracingSurfaceUpdate
{
	const IBuffer* vertex_buffer;
	uint32_t vertex_stride;
	uint32_t surface_offset;
	uint32_t instance;
};

struct RayTracingSurfaceUpdates
{
	IBuffer& vertices;
	IBuffer& triangles;
	IBuffer& materials;
	std::span<const RayTracingSurfaceUpdate> draws;
};


// Shared BLAS builds consume a temporary arena. The alignment is a power of two in bytes.
struct SharedBLASLayout
{
	size_t alignment;
	uint32_t stride;
};

class IBvhOptimization
{
public:
	// An optimized replacement belongs to the tracer until releaseScene. Null keeps the original BLAS.
	virtual IBuffer* optimizeBLAS(ICommandList& commands, IBuffer& geometry, uint32_t triangle_count, uint32_t leaf_triangles) = 0;
	// Null if the backend cannot pack this set of instances into a shared arena.
	virtual std::optional<SharedBLASLayout> getSharedBLASLayout(size_t instance_count, uint32_t max_triangles_per_blas) const = 0;

protected:
	~IBvhOptimization() = default;
};


class IRayScheduling
{
public:
	// Scheduling hints do not change the order of the returned hits.
	virtual void setCompactionMode(ERayCompactionMode mode) = 0;
	virtual void setSortingMode(ERaySortingMode mode) = 0;
	virtual void setSortingBounds(const math::AABB& bounds) = 0;

protected:
	~IRayScheduling() = default;
};


class IRayTracing
{
public:
	// An optional selection supplies the startup request and receives the outcome even on failure.
	static std::unique_ptr<IRayTracing> create(IRenderDevice& device, RayTracingSelection* selection = nullptr);
	virtual ~IRayTracing() = default;
	virtual RayTracingCapabilities getCapabilities() const = 0;

	// Optional, borrowed interfaces remain valid for the lifetime of the tracer.
	virtual IBvhOptimization* getBvhOptimization() { return nullptr; }
	virtual IRayScheduling* getRayScheduling() { return nullptr; }

	virtual bool getBLASBuildSizes(IBuffer& vertices, IBuffer& indices, uint32_t vertex_count, uint32_t triangle_count,
		size_t& result, size_t& scratch) const = 0;
	virtual bool buildBLAS(ICommandList& commands, IBuffer& vertices, IBuffer& indices, uint32_t vertex_count, uint32_t triangle_count,
		IBuffer& result, IBuffer& scratch, size_t result_offset = 0) = 0;
	virtual bool getTLASBuildSizes(uint32_t instance_count, size_t& result, size_t& scratch) const = 0;
	// Local instances precede world-space geometry. UINT32_MAX selects a native, unpartitioned scene.
	virtual bool buildTLAS(ICommandList& commands, std::span<const RayTracingInstance> instances, IBuffer& result, IBuffer& scratch,
		IBuffer& hit_remap, IBuffer* primitive_remap = nullptr, uint32_t first_world_instance = UINT32_MAX) = 0;
	// Update the same local instances in build order, preserving their BLAS references.
	virtual bool updateTLAS(ICommandList& commands, IBuffer& scene, std::span<const RayTracingInstance> local_instances,
		std::span<const RayTracingInstanceHitRemap> remap, const RayTracingSurfaceUpdates* surfaces = nullptr) = 0;
	// Release after the direct queue has finished using the scene, including partially recorded builds.
	virtual void releaseScene(IBuffer& result) = 0;

	// Ray and hit buffers are UAVs. Both ranges start at first_ray. Misses have instance ID kRayTracingMiss.
	// Closest hit writes RayTracingHit. Any hit writes only the uint32_t instance ID.
	virtual bool traceClosestHit(ICommandList& commands, const RayTraceBatch& batch) = 0;
	virtual bool traceAnyHit(ICommandList& commands, const RayTraceBatch& batch) = 0;
	virtual void recordSubmission(uint64_t fence) = 0;

#ifndef BOREAL_DEPLOY
	virtual void beginStats(bool enabled, uint64_t frame, bool sample_traversal = false) = 0;
	virtual void finishStats() = 0;
	virtual const std::optional<RayTraceStats>& getStats() const = 0;
	virtual BvhMemoryStats getBufferMemory(const IBuffer& buffer) const = 0;
	virtual void fillBvhStats(IBuffer& geometry, BvhStats& stats) const = 0;
#endif
};

}  // namespace render
