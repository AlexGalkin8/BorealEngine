#ifndef BOREAL_DIRECTIONAL_SHADOW_SAMPLING_HLSLI
#define BOREAL_DIRECTIONAL_SHADOW_SAMPLING_HLSLI

#include "common/space_transform.hlsli"
#include "common/static_samplers.hlsli"

struct DirectionalShadowSamplingConstants
{
    float4 light_projection_rows[9];
    float4 split_depths_and_blend;
    float4 depth_biases_and_normal_bias;
    float camera_near;
    float camera_far;
    // Negative selects one depth comparison, zero selects PCF, and positive selects PCSS.
    float light_angular_radius_tangent;
};

struct ShadowTile
{
    float2 atlas_dimensions;
    float2 dimensions;
    float2 origin;
    float2 position;
};

static const uint kPcssSampleCount = 16;
static const float kMinPcssRadius = 1.5;
static const float kMaxBlockerSearchRadius = 8.0;
static const float kMaxPcssRadius = 12.0;
static const float2 kPcssDisk[kPcssSampleCount] =
{
    float2(0.18, 0.00), float2(-0.13, 0.21), float2(-0.14, -0.32), float2(0.37, 0.20),
    float2(-0.43, 0.12), float2(0.28, -0.46), float2(0.15, 0.55), float2(-0.51, -0.38),
    float2(0.65, -0.11), float2(-0.49, 0.57), float2(-0.11, -0.74), float2(0.61, 0.51),
    float2(-0.82, -0.04), float2(0.62, -0.65), float2(-0.07, 0.92), float2(-0.58, -0.75)
};

float getDirectionalShadowFilterFootprint(DirectionalShadowSamplingConstants shadow)
{
    if (shadow.light_angular_radius_tangent < 0.0)
        return 0.5;

    // Cover the blocker search, comparison taps and bilinear footprint with a texel of margin.
    return shadow.light_angular_radius_tangent > 0.0 ? max(kMaxPcssRadius, kMaxBlockerSearchRadius) + 2.0 : 3.0;
}

float2 shadowAtlasUv(ShadowTile tile, float2 position)
{
    // Keep the bilinear comparison footprint inside this cascade.
    return (tile.origin + clamp(position, 0.5, tile.dimensions - 0.5)) / tile.atlas_dimensions;
}

float filterPcf(Texture2D<float> shadow_depth, ShadowTile tile, float comparison_depth)
{
    const float2 texel_position = tile.position - 0.5;
    const float2 fraction = frac(texel_position);
    const float2 base_center = floor(texel_position) + 0.5;

    // Pair the four weights (1-f, 1, 1, f) on each axis into two bilinear comparison taps.
    const float2 low_weight = 2.0 - fraction;
    const float2 high_weight = 1.0 + fraction;
    const float2 low_position = base_center - 1.0 + rcp(low_weight);
    const float2 high_position = base_center + 1.0 + fraction / high_weight;
    const float2 low_uv = shadowAtlasUv(tile, low_position);
    const float2 high_uv = shadowAtlasUv(tile, high_position);
    const float low_low = shadow_depth.SampleCmpLevelZero(gShadowSampler, low_uv, comparison_depth) * low_weight.x * low_weight.y;
    const float high_low = shadow_depth.SampleCmpLevelZero(gShadowSampler, float2(high_uv.x, low_uv.y), comparison_depth)
        * high_weight.x * low_weight.y;
    const float low_high = shadow_depth.SampleCmpLevelZero(gShadowSampler, float2(low_uv.x, high_uv.y), comparison_depth)
        * low_weight.x * high_weight.y;
    const float high_high = shadow_depth.SampleCmpLevelZero(gShadowSampler, high_uv, comparison_depth) * high_weight.x * high_weight.y;
    return (low_low + high_low + low_high + high_high) / 9.0;
}

float estimatePenumbraRadius(Texture2D<float> shadow_depth, ShadowTile tile, DirectionalShadowSamplingConstants shadow,
    uint projection_row, float receiver_depth, float comparison_depth)
{
    // Orthographic row lengths convert normalized depth separation to lateral texels in this tile.
    const float depth_to_texels = 0.5 * tile.dimensions.x * length(shadow.light_projection_rows[projection_row].xyz)
        / length(shadow.light_projection_rows[projection_row + 2].xyz);
    const float penumbra_scale = depth_to_texels * shadow.light_angular_radius_tangent;
    const float search_radius = clamp(receiver_depth * penumbra_scale, 2.0, kMaxBlockerSearchRadius);
    float depth_sum = 0.0;
    uint blocker_count = 0;

    [unroll]
    for (uint i = 0; i < kPcssSampleCount; ++i)
    {
        const float2 position = tile.position + kPcssDisk[i] * search_radius;
        if (all(position >= 0.0) && all(position < tile.dimensions))
        {
            const float depth = shadow_depth.Load(int3(int2(tile.origin) + int2(position), 0));
            if (depth < comparison_depth)
            {
                depth_sum += depth;
                ++blocker_count;
            }
        }
    }

    if (blocker_count == 0)
        return 0.0;

    const float average_blocker_depth = depth_sum / float(blocker_count);
    return min((receiver_depth - average_blocker_depth) * penumbra_scale, kMaxPcssRadius);
}

float filterPcss(Texture2D<float> shadow_depth, ShadowTile tile, float comparison_depth, float radius)
{
    if (radius <= kMinPcssRadius)
        return filterPcf(shadow_depth, tile, comparison_depth);

    float visibility = 0.0;
    [unroll]
    for (uint i = 0; i < kPcssSampleCount; ++i)
    {
        const float2 uv = shadowAtlasUv(tile, tile.position + kPcssDisk[i] * radius);
        visibility += shadow_depth.SampleCmpLevelZero(gShadowSampler, uv, comparison_depth);
    }
    visibility /= float(kPcssSampleCount);

    const float weight = saturate(radius - kMinPcssRadius);
    if (weight < 1.0)
        return lerp(filterPcf(shadow_depth, tile, comparison_depth), visibility, weight);

    return visibility;
}

float3 projectDirectionalShadowReceiver(DirectionalShadowSamplingConstants shadow, float3 receiver, uint cascade)
{
    const uint row = cascade * 3;
    const float4 world = float4(receiver, 1.0);
    return float3(dot(shadow.light_projection_rows[row], world),
        dot(shadow.light_projection_rows[row + 1], world), dot(shadow.light_projection_rows[row + 2], world));
}

uint selectDirectionalShadowCascade(DirectionalShadowSamplingConstants shadow, float view_depth)
{
    return view_depth < shadow.split_depths_and_blend.x ? 0 : (view_depth < shadow.split_depths_and_blend.y ? 1 : 2);
}

float getDirectionalShadowBlendStart(DirectionalShadowSamplingConstants shadow, uint cascade)
{
    const float near_depth = cascade == 0 ? shadow.camera_near : shadow.split_depths_and_blend[cascade - 1];
    return lerp(shadow.split_depths_and_blend[cascade], near_depth, shadow.split_depths_and_blend.w);
}

float sampleShadow(Texture2D<float> shadow_depth, DirectionalShadowSamplingConstants shadow, float3 receiver, uint cascade, bool use_cascades)
{
    const float3 ndc = projectDirectionalShadowReceiver(shadow, receiver, cascade);
    const float2 uv = ndcToUv(ndc.xy);
    if (any(uv < 0.0) || any(uv >= 1.0) || ndc.z <= 0.0 || ndc.z >= 1.0)
        return 1.0;

    uint atlas_width, atlas_height;
    shadow_depth.GetDimensions(atlas_width, atlas_height);
    ShadowTile tile;
    tile.atlas_dimensions = float2(atlas_width, atlas_height);
    tile.dimensions = tile.atlas_dimensions / (use_cascades ? 2.0 : 1.0);
    tile.origin = float2(cascade % 2, cascade / 2) * tile.dimensions;
    tile.position = uv * tile.dimensions;
    const float comparison_depth = ndc.z - shadow.depth_biases_and_normal_bias[cascade];

    if (shadow.light_angular_radius_tangent < 0.0)
    {
        const float depth = shadow_depth.Load(int3(int2(tile.origin) + int2(tile.position), 0));
        return comparison_depth <= depth ? 1.0 : 0.0;
    }

    const float2 edge_distance = min(tile.position, tile.dimensions - tile.position);
    const float distance_to_edge = min(edge_distance.x, edge_distance.y);
    const float tile_weight = saturate(distance_to_edge / kMinPcssRadius);
    if (shadow.light_angular_radius_tangent > 0.0 && distance_to_edge > kMinPcssRadius + 0.5)
    {
        const float radius = min(estimatePenumbraRadius(shadow_depth, tile, shadow, cascade * 3, ndc.z, comparison_depth), distance_to_edge - 0.5);
        return filterPcss(shadow_depth, tile, comparison_depth, radius);
    }

    return lerp(1.0, filterPcf(shadow_depth, tile, comparison_depth), tile_weight);
}

float evaluateDirectionalShadow(Texture2D<float> shadow_depth, DirectionalShadowSamplingConstants shadow,
    float3 world, float3 normal, float view_depth)
{
    const bool use_cascades = shadow.split_depths_and_blend.z > 0.0;
    if (use_cascades && view_depth >= shadow.split_depths_and_blend.z)
        return 1.0;

    const float3 receiver = world + normal * shadow.depth_biases_and_normal_bias.w;
    if (!use_cascades)
        return sampleShadow(shadow_depth, shadow, receiver, 0, false);

    const uint cascade = selectDirectionalShadowCascade(shadow, view_depth);
    const float far_depth = shadow.split_depths_and_blend[cascade];
    const float blend_start = getDirectionalShadowBlendStart(shadow, cascade);
    const float visibility = sampleShadow(shadow_depth, shadow, receiver, cascade, true);
    if (view_depth <= blend_start)
        return visibility;

    const float next_visibility = cascade < 2 ? sampleShadow(shadow_depth, shadow, receiver, cascade + 1, true) : 1.0;
    return lerp(visibility, next_visibility, smoothstep(blend_start, far_depth, view_depth));
}

#endif
