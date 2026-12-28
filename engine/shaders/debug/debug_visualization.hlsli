#ifndef BOREAL_DEBUG_VISUALIZATION_HLSLI
#define BOREAL_DEBUG_VISUALIZATION_HLSLI

#include "common/normal_encoding.hlsli"
#include "common/space_transform.hlsli"

float4 visualizeDepth(float depth, float near_plane, float far_plane)
{
    const float z = linearizeDepth(saturate(depth), near_plane, far_plane);
    const float value = log2(far_plane / z) / log2(far_plane / near_plane);
    return float4(saturate(value).xxx, 1.0);
}

float4 visualizeMotion(float2 motion, float coverage)
{
    const float kMotionPreviewScale = 32.0;
    const float2 scaled = motion * kMotionPreviewScale;
    return float4(saturate(float3(0.5 + scaled, length(scaled))) * coverage, 1.0);
}

float4 visualizeNormal(float3 normal, float coverage)
{
    return float4(saturate(normal * 0.5 + 0.5) * coverage, 1.0);
}

#endif // BOREAL_DEBUG_VISUALIZATION_HLSLI
