#pragma once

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

enum class ERayTracingGeometryLod : uint32_t
{
	kHigh = 0,
	kMedium = 1,
	kLow = 2,
};

enum class ERayTracingBvhMode : uint32_t
{
	kFlat = 0,
	kCompressedWide4,
	kSpatialSharedBlas,
	kSpatialSharedWide
};

inline constexpr uint32_t kRayTracingClusterTriangleCounts[] = { 65536, 131072, 262144, 524288, 1048576 };
inline constexpr uint32_t kDefaultRayTracingClusterTriangles = 524288;
inline constexpr uint32_t kRayTracingLeafTriangleCounts[] = { 1, 2, 4, 8 };

}  // namespace render
