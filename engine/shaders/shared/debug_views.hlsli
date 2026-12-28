#ifndef BOREAL_DEBUG_VIEWS_HLSLI
#define BOREAL_DEBUG_VIEWS_HLSLI

#ifdef __cplusplus
#include <cstdint>

namespace render {
#endif

// Keep persisted debug view IDs stable across C++ and shader builds.
enum class EDebugRenderView : uint32_t
{
    kFinal = 0,
    kAlbedo = 1,
    kWorldNormal = 2,
    kLightingHDR = 3,
    kRoughness = 4,
    kMetallic = 5,
    kAmbientOcclusion = 6,
    kShadowMap = 7,
    kMotionVectors = 8,
    kScreenSpaceReflectionHits = 9,
    kScreenSpaceReflectionColor = 10,
    kDirectOnly = 11,
    kDiffuseIblOnly = 12,
    kShadowVisibility = 13,
    kIndirectOnly = 14,
    kSsgiRaw = 15,
    kSoftwareGiSkyBounce = 20,
    kReflectionSources = 21,
    kSoftwareSpecularContribution = 22,
    kDepth = 23,
    kGeometricNormal = 24,
    kEmissive = 25,
    kMaterialOcclusion = 26,
    kSoftwareGiRaw = 27,
    kDiffuseSkyRaw = 28,
    kDiffuseSkyHdr = 29,
    kMaterialSpecular = 30,
    kFilteredRoughness = 31,
};

enum class ETaaDebugView : uint32_t
{
    kOff,
    kHistoryWeight,
    kHistoryDecision,
};

enum class EPassPreviewMode : uint32_t
{
    kHdr,
    kDepth,
    kExposure,
    kLdr,
    kEncodedNormal,
    kWorldNormal,
    kVisibility,
    kMotion,
    kAlbedo,
    kPixel,
};

#ifdef __cplusplus
} // namespace render
#endif

#endif // BOREAL_DEBUG_VIEWS_HLSLI
