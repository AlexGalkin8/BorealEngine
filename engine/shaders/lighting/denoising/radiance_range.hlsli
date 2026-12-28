#ifndef BOREAL_RADIANCE_RANGE_HLSLI
#define BOREAL_RADIANCE_RANGE_HLSLI

// Four stops of headroom keep bright GGX samples in the linear FP16 history.
// A constant power of two preserves the exposure across frames and filter taps.
static const float kGiHistoryScale = 1.0 / 16.0;
static const float kMaxFiniteHalf = 65504.0;

float3 packGiRadiance(float3 radiance)
{
    return clamp(radiance * kGiHistoryScale, 0.0, kMaxFiniteHalf);
}

float3 unpackGiRadiance(float3 radiance)
{
    return radiance / kGiHistoryScale;
}

#endif // BOREAL_RADIANCE_RANGE_HLSLI
