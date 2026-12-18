#ifndef BOREAL_DIFFUSE_SKY_SAMPLING_HLSLI
#define BOREAL_DIFFUSE_SKY_SAMPLING_HLSLI

#include "environment_sampling.hlsli"
#include "gi/software_gi_common.hlsli"

float3 sampleUnoccludedSky(Texture2D<float4> environment, SoftwareGiRay ray, uint occluder)
{
    if (ray.max_t <= 0.0 || occluder != kSoftwareGiMiss)
    {
        return 0.0;
    }
    // Cosine-weighted sampling cancels the Lambert cosine and 1/pi.
    return max(sampleEquirectangular(environment, ray.direction), 0.0);
}

#endif
