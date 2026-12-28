#include "common/fullscreen_triangle.hlsli"
#include "debug/debug_visualization.hlsli"
#include "shared/debug_views.hlsli"
#include "common/static_samplers.hlsli"

#ifdef CUBE_PREVIEW
TextureCube<float4> gResource : register(t0);
#else
Texture2D<float4> gResource : register(t0);
Texture2D<float4> gBaseColor : register(t1);
#endif

cbuffer PassResourcePreview : register(b0)
{
    float2 gInverseOutputSize;
    float2 gDepthRange;
    EPassPreviewMode gMode;
}

#ifdef CUBE_PREVIEW
float3 cubeDirection(uint face, float2 uv)
{
    const float2 p = uv * 2.0 - 1.0;
    switch (face)
    {
    case 0: return float3(1.0, -p.y, -p.x);
    case 1: return float3(-1.0, -p.y, p.x);
    case 2: return float3(p.x, 1.0, p.y);
    case 3: return float3(p.x, -1.0, -p.y);
    case 4: return float3(p.x, -p.y, 1.0);
    default: return float3(-p.x, -p.y, -1.0);
    }
}
#endif

float4 pixelShader(float4 position : SV_POSITION) : SV_Target
{
    uint width, height;
    gResource.GetDimensions(width, height);
#ifdef CUBE_PREVIEW
    const float aspect = (3.0 * width) / (2.0 * height);
#else
    const float aspect = float(width) / height;
#endif
    const float display_aspect = gInverseOutputSize.y / gInverseOutputSize.x;
    const float2 fit = float2(min(aspect / display_aspect, 1.0), min(display_aspect / aspect, 1.0));
    // For a 1x1 readback the second pair of constants holds the source texel center.
    const float2 uv = gMode == EPassPreviewMode::kPixel ? gDepthRange : (position.xy * gInverseOutputSize - 0.5) / fit + 0.5;
    if (any(uv < 0.0) || any(uv >= 1.0))
    {
        return float4(0.025, 0.028, 0.03, 1.0);
    }
#ifdef CUBE_PREVIEW
    const float2 tile = uv * float2(3.0, 2.0);
    const uint2 face = uint2(tile);
    const float4 value = gResource.SampleLevel(gPointClampSampler, cubeDirection(face.y * 3 + face.x, frac(tile)), 0);
#else
    const float4 value = gResource.SampleLevel(gPointClampSampler, uv, 0);
#endif

    if (gMode == EPassPreviewMode::kPixel) return value;
    if (gMode == EPassPreviewMode::kDepth)
    {
        return visualizeDepth(value.r, gDepthRange.x, gDepthRange.y);
    }
    if (gMode == EPassPreviewMode::kExposure)
    {
        const float multiplier = exp2(value.r);
        const float visible = multiplier / (1.0 + multiplier);
        return float4(visible.xxx, 1.0);
    }

#ifndef CUBE_PREVIEW
    if (gMode == EPassPreviewMode::kEncodedNormal || gMode == EPassPreviewMode::kWorldNormal || gMode == EPassPreviewMode::kMotion)
    {
        const float coverage = gBaseColor.SampleLevel(gPointClampSampler, uv, 0).a;
        if (gMode == EPassPreviewMode::kMotion) return visualizeMotion(value.xy, coverage);
        const float3 normal = gMode == EPassPreviewMode::kEncodedNormal ? decodeOctahedralNormal(value.xy) : value.xyz;
        return visualizeNormal(normal, coverage);
    }
#endif
    if (gMode == EPassPreviewMode::kVisibility) return float4(value.rrr, 1.0);
    // Match a linear 0..1 RGB texture inspection. The float readback above stays unclipped.
    return float4(saturate(value.rgb), 1.0);
}
