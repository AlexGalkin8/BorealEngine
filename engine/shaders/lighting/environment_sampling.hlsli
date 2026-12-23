#ifndef BOREAL_ENVIRONMENT_SAMPLING_HLSLI
#define BOREAL_ENVIRONMENT_SAMPLING_HLSLI

#include "common/shader_constants.hlsli"
#include "common/static_samplers.hlsli"

float3 sampleEquirectangular(Texture2D<float4> environment, float3 direction)
{
    const float u = atan2(direction.x, direction.z) / (2.0 * kPi) + 0.5;
    const float v = acos(clamp(direction.y, -1.0, 1.0)) / kPi;
    uint width, height;
    environment.GetDimensions(width, height);
    // Longitude wraps. Keep the filter footprint away from the opposite pole.
    const float half_texel_v = 0.5 / height;
    const float2 uv = float2(u, clamp(v, half_texel_v, 1.0 - half_texel_v));
    return environment.SampleLevel(gLinearWrapSampler, uv, 0).rgb;
}

#endif
