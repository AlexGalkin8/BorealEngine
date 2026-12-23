#include "common/fullscreen_triangle.hlsli"
#include "common/normal_encoding.hlsli"
#include "common/space_transform.hlsli"
#include "common/static_samplers.hlsli"

#ifdef CUBE_PREVIEW
TextureCube<float4> gResource : register(t0);
#else
Texture2D<float4> gResource : register(t0);
#endif

cbuffer PassResourcePreview : register(b0)
{
    float2 gInverseOutputSize;
    float2 gDepthRange;
    uint gMode;
}

static const uint kDepth = 1;
static const uint kExposure = 2;
static const uint kLdr = 3;
static const uint kEncodedNormal = 4;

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
    const float2 uv = (position.xy * gInverseOutputSize - 0.5) / fit + 0.5;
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

    if (gMode == kDepth)
    {
        const float near_plane = gDepthRange.x;
        const float far_plane = gDepthRange.y;
        const float depth = linearizeDepth(saturate(value.r), near_plane, far_plane);
        const float visible = saturate(log2(1.0 + depth) / log2(1.0 + far_plane));
        return float4(visible.xxx, 1.0);
    }
    if (gMode == kExposure)
    {
        const float multiplier = exp2(value.r);
        const float visible = multiplier / (1.0 + multiplier);
        return float4(visible.xxx, 1.0);
    }

    if (gMode == kEncodedNormal)
    {
        return float4(decodeOctahedralNormal(value.xy) * 0.5 + 0.5, 1.0);
    }

    const float3 color = max(value.rgb, 0.0);
    const float3 mapped = gMode == kLdr ? saturate(color) : color / (1.0 + color);
    const float3 display = gMode == kLdr ? mapped : pow(mapped, 1.0 / 2.2);
    return float4(display, 1.0);
}
