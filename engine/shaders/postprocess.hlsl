#include "fullscreen_triangle.hlsli"
#include "shader_constants.hlsli"
#include "static_samplers.hlsli"

Texture2D<float4> gSceneLighting : register(t0);
Texture2D<float4> gAlbedo : register(t1);
Texture2D<float4> gWorldNormal : register(t2);
Texture2D<float2> gMaterial : register(t3);
Texture2D<float> gAmbientOcclusion : register(t4);
Texture2D<float> gShadowMap : register(t5);
Texture2D<float2> gMotionVectors : register(t6);

cbuffer Postprocess : register(b0)
{
    float gExposure;
    uint gDebugView;
}

float3 encodeSrgb(float3 linear_color)
{
    return lerp(kSrgbLinearScale * linear_color, kSrgbPowerScale * pow(linear_color, kSrgbExponent) - kSrgbPowerOffset,
        step(kSrgbLinearThreshold, linear_color));
}

float4 pixelShader(float4 position : SV_POSITION) : SV_Target
{
    const int3 coordinates = int3(int2(position.xy), 0);
    if (gDebugView == 1)
    {
        return float4(encodeSrgb(saturate(gAlbedo.Load(coordinates).rgb)), 1.0);
    }
    if (gDebugView == 2)
    {
        const float coverage = gAlbedo.Load(coordinates).a;
        const float3 normal = gWorldNormal.Load(coordinates).xyz;
        return float4(saturate(normal * 0.5 + 0.5) * coverage, 1.0);
    }

    if (gDebugView == 4 || gDebugView == 5)
    {
        const float2 material = gMaterial.Load(coordinates);
        const float value = gDebugView == 4 ? material.r : material.g;
        return float4(value.xxx, 1.0);
    }

    if (gDebugView == 6)
    {
        uint width, height;
        gSceneLighting.GetDimensions(width, height);
        const float2 uv = position.xy / float2(width, height);
        const float visibility = gAmbientOcclusion.SampleLevel(gPointClampSampler, uv, 0.0);
        return float4(visibility.xxx, 1.0);
    }

    if (gDebugView == 7)
    {
        uint width, height, shadow_width, shadow_height;
        gSceneLighting.GetDimensions(width, height);
        gShadowMap.GetDimensions(shadow_width, shadow_height);
        const float2 uv = position.xy / float2(width, height);
        const float depth = gShadowMap.Load(int3(int2(uv * float2(shadow_width, shadow_height)), 0));
        return float4(depth.xxx, 1.0);
    }

    if (gDebugView == 8)
    {
        const float coverage = gAlbedo.Load(coordinates).a;
        const float kMotionPreviewScale = 32.0;
        const float2 motion = gMotionVectors.Load(coordinates) * kMotionPreviewScale;
        return float4(saturate(float3(0.5 + motion, length(motion))) * coverage, 1.0);
    }

    const float3 hdr = max(gSceneLighting.Load(coordinates).rgb, 0.0);
    const float3 exposed = hdr * gExposure;
    const float3 linear_color = gDebugView == 3 ? saturate(hdr) : exposed / (1.0 + exposed);
    return float4(encodeSrgb(linear_color), 1.0);
}
