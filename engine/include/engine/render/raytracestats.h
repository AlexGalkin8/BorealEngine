#pragma once

#include <engine/render/raytracing.h>

#include <array>
#include <cstdint>
#include <optional>


namespace render {

enum class ERayTraceStage : uint32_t
{
	kDiffusePrimary,
	kGiPrimary,
	kGiBounce,
	kGiSky,
	kGiSun,
	kGiPoint,
	kSpecularPrimary,
	kSpecularBounce,
	kSpecularSun,
	kSpecularPoint,
	kCount
};

struct RayTraceCounts
{
	uint32_t submitted = 0;
	uint32_t valid = 0;
	uint32_t hits = 0;
	uint32_t csm_resolved = 0;
};

struct BvhMemoryStats
{
	uint64_t buffer_bytes = 0;
	uint64_t allocated_bytes = 0;

	BvhMemoryStats& operator+=(const BvhMemoryStats& other)
	{
		buffer_bytes += other.buffer_bytes;
		allocated_bytes += other.allocated_bytes;
		return *this;
	}
};

struct BvhStats
{
	uint64_t revision = 0;
	ERayTracingBvhMode mode{};
	uint32_t geometry_lod = 0;
	uint32_t triangles = 0;
	uint32_t blas_count = 0;
	uint32_t instance_count = 0;
	uint64_t binary_nodes = 0;
	uint64_t binary_leaves = 0;
	uint64_t tlas_nodes = 0;
	uint32_t alternate_roots = 0;
	uint32_t alternate_tlas_nodes = 0;
	std::optional<uint32_t> wide_nodes;
	std::optional<uint32_t> wide_leaves;
	std::optional<uint32_t> wide_records;
	uint64_t wide_record_capacity = 0;
	BvhMemoryStats native_blas_memory;
	BvhMemoryStats native_tlas_memory;
	BvhMemoryStats update_scratch;
	BvhMemoryStats binary_memory;
	BvhMemoryStats wide_memory;
	BvhMemoryStats alternate_tlas_memory;
	BvhMemoryStats remap_memory;
	BvhMemoryStats build_scratch;

	BvhMemoryStats getTotalMemory() const
	{
		auto total = binary_memory;
		total += native_blas_memory;
		total += native_tlas_memory;
		total += update_scratch;
		total += wide_memory;
		total += alternate_tlas_memory;
		total += remap_memory;
		return total;
	}
};

struct BvhTraversalCounts
{
	uint32_t sampled_rays = 0;
	uint32_t node_visits = 0;
	uint32_t triangle_tests = 0;
	uint32_t instance_entries = 0;
};

struct RayTraceStats
{
	uint64_t frame = 0;
	std::array<RayTraceCounts, static_cast<uint32_t>(ERayTraceStage::kCount)> stages;
	BvhTraversalCounts closest;
	BvhTraversalCounts any;
};

}  // namespace render
