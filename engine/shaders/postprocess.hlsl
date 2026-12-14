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
Texture2D<float4> gAutoExposure : register(t7);
Texture2D<float4> gReflectionHits : register(t8);

cbuffer Postprocess : register(b0)
{
    float gExposure;
    uint gDebugView;
    uint gTaaDebugView;
    uint gAutoExposureEnabled;
}

float3 encodeSrgb(float3 linear_color)
{
    return lerp(kSrgbLinearScale * linear_color, kSrgbPowerScale * pow(linear_color, kSrgbExponent) - kSrgbPowerOffset,
        step(kSrgbLinearThreshold, linear_color));
}

float3 visualizeTaaHistory(float encoded_history)
{
    const bool history_clamped = encoded_history >= kTaaClampedHistoryOffset;
    if (gTaaDebugView == 1)
    {
        const float weight = encoded_history - (history_clamped ? kTaaClampedHistoryOffset : 0.0);
        return saturate(weight).xxx;
    }
    if (encoded_history == kTaaNoHistory)
    {
        return float3(0.4, 0.4, 0.4);
    }
    if (encoded_history == kTaaHistoryOffScreen)
    {
        return float3(0.1, 0.45, 1.0);
    }
    if (encoded_history == kTaaHistoryDepthMismatch)
    {
        return float3(1.0, 0.15, 0.1);
    }
    return history_clamped ? float3(1.0, 0.8, 0.1) : float3(0.15, 0.8, 0.2);
}

float4 pixelShader(float4 position : SV_POSITION) : SV_Target
{
    const int3 coordinates = int3(int2(position.xy), 0);
    if (gTaaDebugView != 0)
    {
        return float4(visualizeTaaHistory(gSceneLighting.Load(coordinates).a), 1.0);
    }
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

    if (gDebugView == 13)
    {
        uint width, height;
        gSceneLighting.GetDimensions(width, height);
        const float2 uv = position.xy / float2(width, height);
        const float visibility = gShadowMap.SampleLevel(gPointClampSampler, uv, 0.0);
        return float4(visibility.xxx * gAlbedo.Load(coordinates).a, 1.0);
    }

    if (gDebugView == 8)
    {
        const float coverage = gAlbedo.Load(coordinates).a;
        const float kMotionPreviewScale = 32.0;
        const float2 motion = gMotionVectors.Load(coordinates) * kMotionPreviewScale;
        return float4(saturate(float3(0.5 + motion, length(motion))) * coverage, 1.0);
    }

    if (gDebugView == 9)
    {
        const float4 hit = gReflectionHits.Load(coordinates);
        return float4(float3(hit.xy, 1.0) * saturate(hit.a), 1.0);
    }

    float3 color;
    if (gDebugView == 10)
    {
        const float4 hit = gReflectionHits.Load(coordinates);
        if (hit.a <= 0.0)
            return float4(0.0, 0.0, 0.0, 1.0);
        color = gSceneLighting.SampleLevel(gLinearClampSampler, hit.xy, 0.0).rgb;
    }
    else if (gDebugView == 16 || gDebugView == 18)
    {
        uint width, height;
        gAlbedo.GetDimensions(width, height);
        const float2 uv = position.xy / float2(width, height);
        const float4 gather = gSceneLighting.SampleLevel(gPointClampSampler, uv, 0.0);
        if (gDebugView == 18)
        {
            // Red marks a fresh sample, green marks the history cap, and black marks missing history.
            const float history = saturate((gather.a - 1.0) / (kMaxRsmHistoryFrames - 1.0));
            const float3 history_color = lerp(float3(1.0, 0.15, 0.08), float3(0.08, 0.85, 0.20), history);
            return float4(gather.a > 0.0 ? history_color : 0.0, 1.0);
        }
        color = gather.rgb;
    }
    else
    {
        color = gSceneLighting.Load(coordinates).rgb;
    }

    const float3 hdr = max(color, 0.0);
    const float adapted_ev = gAutoExposureEnabled != 0 ? gAutoExposure.Load(int3(0, 0, 0)).x : 0.0;
    const float3 exposed = hdr * (gExposure * exp2(adapted_ev));
    const float3 linear_color = gDebugView == 3 ? saturate(hdr) : exposed / (1.0 + exposed);
    return float4(encodeSrgb(linear_color), 1.0);
}
