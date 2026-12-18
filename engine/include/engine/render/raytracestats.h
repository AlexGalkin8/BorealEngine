#pragma once

#include <array>
#include <cstdint>


namespace render {

enum class ERayCompactionMode : uint32_t
{
	kDisabled,
	kAnyHit,
	kAll,
	kPrimary
};

enum class ERaySortingMode : uint32_t
{
	kDisabled,
	kDirection,
	kOriginDirection
};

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
	kProbePrimary,
	kProbeSun,
	kProbePoint,
	kCount
};

struct RayTraceCounts
{
	uint32_t submitted = 0;
	uint32_t valid = 0;
	uint32_t hits = 0;
	uint32_t traced = 0;
	uint32_t csm_resolved = 0;
};

struct RayTraceStats
{
	uint64_t frame = 0;
	std::array<RayTraceCounts, static_cast<uint32_t>(ERayTraceStage::kCount)> stages;
};

}  // namespace render
