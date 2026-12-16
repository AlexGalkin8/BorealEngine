#pragma once

#include <array>
#include <cstdint>


namespace render {

enum class ERayTraceStage : uint32_t
{
	kSharedPrimary,
	kDiffuseSky,
	kGiPrimary,
	kGiBounce,
	kGiSky,
	kGiSun,
	kGiPoint,
	kSpecularPrimary,
	kSpecularSky,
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
};

struct RayTraceStats
{
	uint64_t frame = 0;
	std::array<RayTraceCounts, static_cast<uint32_t>(ERayTraceStage::kCount)> stages;
};

}  // namespace render
