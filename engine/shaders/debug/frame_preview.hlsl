#include "common/fullscreen_triangle.hlsli"
#include "common/static_samplers.hlsli"

Texture2D<float4> gFrameColor : register(t0);

cbuffer FrameImageViewport : register(b0)
{
    float2 gViewportOrigin;
    float2 gViewportSize;
}

float4 pixelShader(float4 position : SV_POSITION) : SV_Target
{
    const float2 uv = (position.xy - gViewportOrigin) / gViewportSize;
    return gFrameColor.SampleLevel(gLinearClampSampler, uv, 0.0);
}
