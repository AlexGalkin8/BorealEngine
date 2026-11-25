#include "space_transform.hlsli"

Texture2D<float> gDepth : register(t0);
Texture2D<float4> gWorldNormal : register(t1);
RWTexture2D<float> gAmbientVisibility : register(u0);

cbuffer AmbientOcclusion : register(b0)
{
    float4x4 gInverseViewProjection;
    float4x4 gViewProjection;
}

float calculateAmbientVisibility(uint2 pixel, uint2 dimensions, float3 world_position, float3 world_normal)
{
    // Replace neutral visibility with hemisphere sampling and depth comparison.
    return 1.0;
}

[numthreads(8, 8, 1)]
void computeShader(uint3 thread_id : SV_DispatchThreadID)
{
    uint width, height;
    gAmbientVisibility.GetDimensions(width, height);
    const uint2 dimensions = uint2(width, height);
    const uint2 pixel = thread_id.xy;
    if (any(pixel >= dimensions))
    {
        return;
    }

    const int3 coordinates = int3(pixel, 0);
    const float depth = gDepth.Load(coordinates);
    const float3 normal = gWorldNormal.Load(coordinates).xyz;
    const float normal_length_squared = dot(normal, normal);
    if (depth >= 1.0 || normal_length_squared <= 0.0)
    {
        gAmbientVisibility[pixel] = 1.0;
        return;
    }

    const float2 pixel_center = float2(pixel) + 0.5;
    const float3 world_position = reconstructWorldPosition(pixel_center, depth, dimensions, gInverseViewProjection);
    gAmbientVisibility[pixel] = calculateAmbientVisibility(pixel, dimensions, world_position, normal * rsqrt(normal_length_squared));
}
