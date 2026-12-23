#include "shared/postprocess.hlsli"
#include "common/fullscreen_triangle.hlsli"
#include "common/static_samplers.hlsli"

Texture2D<float4> gColor : register(t0);

// FXAA operates on display-encoded values, unlike the linear exposure histogram.
static const float3 kFxaaLumaWeights = float3(0.299, 0.587, 0.114);
static const float kMinContrast = 0.0312;
static const float kRelativeContrast = 0.125;
static const float kSubpixelStrength = 0.75;
ConstantBuffer<FxaaConstants> gFxaa : register(b0);;

float sampleLuma(float2 uv)
{
    // Tone mapping already writes sRGB-encoded RGB to the UNORM input.
    return dot(gColor.SampleLevel(gLinearClampSampler, uv, 0).rgb, kFxaaLumaWeights);
}

float4 pixelShader(float4 position : SV_POSITION) : SV_TARGET
{
    uint width, height;
    gColor.GetDimensions(width, height);
    const float2 texel = rcp(float2(width, height));
    const float2 uv = position.xy * texel;
    const float4 center_color = gColor.Load(int3(int2(position.xy), 0));
    const float center = dot(center_color.rgb, kFxaaLumaWeights);
    const float north = sampleLuma(uv - float2(0.0, texel.y));
    const float south = sampleLuma(uv + float2(0.0, texel.y));
    const float west = sampleLuma(uv - float2(texel.x, 0.0));
    const float east = sampleLuma(uv + float2(texel.x, 0.0));
    const float low = min(center, min(min(north, south), min(west, east)));
    const float high = max(center, max(max(north, south), max(west, east)));
    const float contrast = high - low;
    if (contrast < max(kMinContrast, high * kRelativeContrast))
        return center_color;

    const float nw = sampleLuma(uv + texel * float2(-1.0, -1.0));
    const float ne = sampleLuma(uv + texel * float2(1.0, -1.0));
    const float sw = sampleLuma(uv + texel * float2(-1.0, 1.0));
    const float se = sampleLuma(uv + texel * float2(1.0, 1.0));
    const float horizontal = abs(nw + sw - 2.0 * west) + 2.0 * abs(north + south - 2.0 * center) + abs(ne + se - 2.0 * east);
    const float vertical = abs(nw + ne - 2.0 * north) + 2.0 * abs(west + east - 2.0 * center) + abs(sw + se - 2.0 * south);
    const bool along_x = horizontal >= vertical;
    const float negative_neighbor = along_x ? north : west;
    const float positive_neighbor = along_x ? south : east;
    const bool use_negative = abs(center - negative_neighbor) >= abs(center - positive_neighbor);
    const float neighbor = use_negative ? negative_neighbor : positive_neighbor;
    const float2 across = (along_x ? float2(0.0, texel.y) : float2(texel.x, 0.0)) * (use_negative ? -1.0 : 1.0);
    const float2 along = along_x ? float2(texel.x, 0.0) : float2(0.0, texel.y);

    // Search along the edge for endpoints, measuring against the luma halfway across it.
    const float reference = (center + neighbor) * 0.5;
    const float threshold = abs(center - neighbor) * 0.25;
    const float2 edge_uv = uv + across * 0.5;
    float negative_delta = 0.0;
    float positive_delta = 0.0;
    int negative_distance = 0;
    int positive_distance = 0;
    for (int step = 1; step <= gFxaa.search_steps && (negative_distance == 0 || positive_distance == 0); ++step)
    {
        if (negative_distance == 0)
        {
            negative_delta = sampleLuma(edge_uv - along * step) - reference;
            if (abs(negative_delta) >= threshold)
                negative_distance = step;
        }
        if (positive_distance == 0)
        {
            positive_delta = sampleLuma(edge_uv + along * step) - reference;
            if (abs(positive_delta) >= threshold)
                positive_distance = step;
        }
    }

    const int left = negative_distance > 0 ? negative_distance : gFxaa.search_steps + 1;
    const int right = positive_distance > 0 ? positive_distance : gFxaa.search_steps + 1;
    const float nearest_delta = left <= right ? negative_delta : positive_delta;
    const bool crosses_edge = (nearest_delta < 0.0) != (center < reference);
    const float edge_blend = min(left, right) <= gFxaa.search_steps && crosses_edge ? 0.5 - float(min(left, right)) / (left + right) : 0.0;
    const float neighborhood = (2.0 * (north + south + west + east) + nw + ne + sw + se) / 12.0;
    const float subpixel = smoothstep(0.0, 1.0, abs(neighborhood - center) / contrast);
    const float blend = max(edge_blend, kSubpixelStrength * subpixel * subpixel);
    return gColor.SampleLevel(gLinearClampSampler, uv + across * blend, 0);
}
