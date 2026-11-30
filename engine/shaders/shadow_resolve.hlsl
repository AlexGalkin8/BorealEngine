#include "fullscreen_triangle.hlsli"
#include "static_samplers.hlsli"

Texture2D<float> gSceneDepth : register(t0);
Texture2D<float> gShadowDepth : register(t1);
Texture2D<float4> gWorldNormal : register(t2);

cbuffer ShadowResolve : register(b0)
{
    float4x4 gInverseViewProjection;
    float4 gLightProjectionRows[9];
    float4 gSplitDepthsAndBlend;
    float4 gDepthBiasesAndNormalBias;
    float gCameraNear;
    float gCameraFar;
    uint gCascadeCount;
}

float sampleShadow(float3 receiver, uint cascade)
{
    const uint row = cascade * 3;
    const float4 world = float4(receiver, 1.0);
    const float3 ndc = float3(dot(gLightProjectionRows[row], world),
        dot(gLightProjectionRows[row + 1], world), dot(gLightProjectionRows[row + 2], world));
    const float2 uv = ndcToUv(ndc.xy);
    if (any(uv < 0.0) || any(uv >= 1.0) || ndc.z <= 0.0 || ndc.z >= 1.0)
        return 1.0;

    uint shadow_width, shadow_height;
    gShadowDepth.GetDimensions(shadow_width, shadow_height);
    const float2 atlas_dimensions = float2(shadow_width, shadow_height);
    const float2 tile_dimensions = atlas_dimensions / (gCascadeCount > 1 ? 2.0 : 1.0);
    const float2 tile_origin = float2(cascade % 2, cascade / 2) * tile_dimensions;
    const float2 tile_position = uv * tile_dimensions;
    const float2 texel_position = tile_position - 0.5;
    const float2 fraction = frac(texel_position);
    const float2 base_center = floor(texel_position) + 0.5;

    // Pair the four weights (1-f, 1, 1, f) on each axis into two bilinear comparison taps.
    const float2 low_weight = 2.0 - fraction;
    const float2 high_weight = 1.0 + fraction;
    const float2 low_position = base_center - 1.0 + rcp(low_weight);
    const float2 high_position = base_center + 1.0 + fraction / high_weight;

    // Restrict each hardware filter footprint to the current cascade tile.
    const float2 low_uv = (tile_origin + clamp(low_position, 0.5, tile_dimensions - 0.5)) / atlas_dimensions;
    const float2 high_uv = (tile_origin + clamp(high_position, 0.5, tile_dimensions - 0.5)) / atlas_dimensions;
    const float comparison_depth = ndc.z - gDepthBiasesAndNormalBias[cascade];
    const float low_low = gShadowDepth.SampleCmpLevelZero(gShadowSampler, low_uv, comparison_depth) * low_weight.x * low_weight.y;
    const float high_low = gShadowDepth.SampleCmpLevelZero(gShadowSampler, float2(high_uv.x, low_uv.y), comparison_depth)
        * high_weight.x * low_weight.y;
    const float low_high = gShadowDepth.SampleCmpLevelZero(gShadowSampler, float2(low_uv.x, high_uv.y), comparison_depth)
        * low_weight.x * high_weight.y;
    const float high_high = gShadowDepth.SampleCmpLevelZero(gShadowSampler, high_uv, comparison_depth) * high_weight.x * high_weight.y;

    const float2 edge_distance = min(tile_position, tile_dimensions - tile_position);
    const float tile_weight = saturate(min(edge_distance.x, edge_distance.y) / 1.5);
    return lerp(1.0, (low_low + high_low + low_high + high_high) / 9.0, tile_weight);
}

float pixelShader(float4 position : SV_POSITION) : SV_Target
{
    const int3 pixel = int3(int2(position.xy), 0);
    const float depth = gSceneDepth.Load(pixel);
    if (depth >= 1.0)
        return 1.0;

    const float view_depth = linearizeDepth(depth, gCameraNear, gCameraFar);
    if (gCascadeCount > 1 && view_depth >= gSplitDepthsAndBlend.z)
        return 1.0;

    uint width, height;
    gSceneDepth.GetDimensions(width, height);
    const float3 world = reconstructWorldPosition(position.xy, depth, float2(width, height), gInverseViewProjection);
    const float3 normal = gWorldNormal.Load(pixel).xyz;
    const float3 receiver = world + normal * gDepthBiasesAndNormalBias.w;
    if (gCascadeCount == 1)
        return sampleShadow(receiver, 0);

    const uint cascade = view_depth < gSplitDepthsAndBlend.x ? 0 : (view_depth < gSplitDepthsAndBlend.y ? 1 : 2);
    const float near_depth = cascade == 0 ? gCameraNear : gSplitDepthsAndBlend[cascade - 1];
    const float far_depth = gSplitDepthsAndBlend[cascade];
    const float blend_start = lerp(far_depth, near_depth, gSplitDepthsAndBlend.w);
    const float visibility = sampleShadow(receiver, cascade);
    if (view_depth <= blend_start)
        return visibility;

    const float next_visibility = cascade + 1 < gCascadeCount ? sampleShadow(receiver, cascade + 1) : 1.0;
    return lerp(visibility, next_visibility, smoothstep(blend_start, far_depth, view_depth));
}
