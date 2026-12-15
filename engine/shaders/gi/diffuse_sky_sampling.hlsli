#ifndef BOREAL_DIFFUSE_SKY_SAMPLING_HLSLI
#define BOREAL_DIFFUSE_SKY_SAMPLING_HLSLI

#include "environment_sampling.hlsli"
#include "gi/software_gi_common.hlsli"

uint diffuseSkySharedSample(uint2 pixel, uint frame, uint ray_count)
{
    uint hash = (pixel.x * 1597334677u) ^ (pixel.y * 3812015801u) ^ (frame * 2798796415u);
    hash = (hash ^ (hash >> 16)) * 2246822519u;
    return (hash ^ (hash >> 13)) % ray_count;
}

float3 sampleDiffuseSkyDirection(float3 normal, float3 tangent, float3 bitangent, float radius_squared, float angle)
{
    float sine, cosine;
    sincos(angle, sine, cosine);
    return sqrt(1.0 - radius_squared) * normal + sqrt(radius_squared) * (cosine * tangent + sine * bitangent);
}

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
