#include "shared/postprocess.hlsli"
#include "common/fullscreen_triangle.hlsli"
#include "common/color.hlsli"
#include "postprocess/antialiasing/taa_history.hlsli"
#include "common/static_samplers.hlsli"

Texture2D<float4> gSceneLighting : register(t0);
Texture2D<float4> gAlbedo : register(t1);
Texture2D<float4> gWorldNormal : register(t2);
Texture2D<float2> gMaterial : register(t3);
Texture2D<float> gAmbientOcclusion : register(t4);
Texture2D<float> gShadowMap : register(t5);
Texture2D<float2> gMotionVectors : register(t6);
Texture2D<float4> gAutoExposure : register(t7);
Texture2D<float4> gReflectionHits : register(t8);

ConstantBuffer<ToneMappingConstants> gPost : register(b0);

float4 pixelShader(float4 position : SV_POSITION) : SV_Target
{
    const int3 coordinates = int3(int2(position.xy), 0);
    if (gPost.taa_debug_view != 0)
    {
        return float4(visualizeTaaHistory(gSceneLighting.Load(coordinates).a, gPost.taa_debug_view), 1.0);
    }
    if (gPost.debug_view == 1)
    {
        return float4(encodeSrgb(saturate(gAlbedo.Load(coordinates).rgb)), 1.0);
    }
    if (gPost.debug_view == 2)
    {
        const float coverage = gAlbedo.Load(coordinates).a;
        const float3 normal = gWorldNormal.Load(coordinates).xyz;
        return float4(saturate(normal * 0.5 + 0.5) * coverage, 1.0);
    }

    if (gPost.debug_view == 4 || gPost.debug_view == 5)
    {
        const float2 material = gMaterial.Load(coordinates);
        const float value = gPost.debug_view == 4 ? material.r : material.g;
        return float4(value.xxx, 1.0);
    }

    if (gPost.debug_view == 6)
    {
        uint width, height;
        gSceneLighting.GetDimensions(width, height);
        const float2 uv = position.xy / float2(width, height);
        const float visibility = gAmbientOcclusion.SampleLevel(gPointClampSampler, uv, 0.0);
        return float4(visibility.xxx, 1.0);
    }

    if (gPost.debug_view == 7)
    {
        uint width, height, shadow_width, shadow_height;
        gSceneLighting.GetDimensions(width, height);
        gShadowMap.GetDimensions(shadow_width, shadow_height);
        const float2 uv = position.xy / float2(width, height);
        const float depth = gShadowMap.Load(int3(int2(uv * float2(shadow_width, shadow_height)), 0));
        return float4(depth.xxx, 1.0);
    }

    if (gPost.debug_view == 13)
    {
        uint width, height;
        gSceneLighting.GetDimensions(width, height);
        const float2 uv = position.xy / float2(width, height);
        const float visibility = gShadowMap.SampleLevel(gPointClampSampler, uv, 0.0);
        return float4(visibility.xxx * gAlbedo.Load(coordinates).a, 1.0);
    }

    if (gPost.debug_view == 8)
    {
        const float coverage = gAlbedo.Load(coordinates).a;
        const float kMotionPreviewScale = 32.0;
        const float2 motion = gMotionVectors.Load(coordinates) * kMotionPreviewScale;
        return float4(saturate(float3(0.5 + motion, length(motion))) * coverage, 1.0);
    }

    if (gPost.debug_view == 9)
    {
        const float4 hit = gReflectionHits.Load(coordinates);
        return float4(float3(hit.xy, 1.0) * saturate(hit.a), 1.0);
    }

    float3 color;
    if (gPost.debug_view == 10)
    {
        const float4 hit = gReflectionHits.Load(coordinates);
        if (hit.a <= 0.0)
            return float4(0.0, 0.0, 0.0, 1.0);
        color = gSceneLighting.SampleLevel(gLinearClampSampler, hit.xy, 0.0).rgb;
    }
    else
    {
        color = gSceneLighting.Load(coordinates).rgb;
    }

    const float3 hdr = max(color, 0.0);
    const float adapted_ev = gPost.auto_exposure_enabled != 0 ? gAutoExposure.Load(int3(0, 0, 0)).x : 0.0;
    const float3 exposed = hdr * (gPost.exposure * exp2(adapted_ev));
    const float3 linear_color = gPost.debug_view == 3 ? saturate(hdr) : exposed / (1.0 + exposed);
    return float4(encodeSrgb(linear_color), 1.0);
}
