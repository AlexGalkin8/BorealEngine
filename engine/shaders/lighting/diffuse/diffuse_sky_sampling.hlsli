#ifndef BOREAL_DIFFUSE_SKY_SAMPLING_HLSLI
#define BOREAL_DIFFUSE_SKY_SAMPLING_HLSLI

#include "lighting/environment_sampling.hlsli"
#include "lighting/indirect/raytraced_gi.hlsli"

float3 sampleUnoccludedSky(Texture2D<float4> environment, RayTracingRay ray, uint occluder)
{
    if (ray.max_t <= 0.0 || occluder != kRayTracingMiss)
    {
        return 0.0;
    }
    // Cosine-weighted sampling cancels the Lambert cosine and 1/pi.
    return max(sampleEquirectangular(environment, ray.direction), 0.0);
}

#endif
