#include "fullscreen_triangle.hlsli"
#include "normal_encoding.hlsli"
#include "ssgi_material.hlsli"

Texture2D<float> gDepth : register(t0);
Texture2D<float4> gWorldNormal : register(t1);
Texture2D<float4> gBaseColor : register(t2);
Texture2D<float2> gMaterial : register(t3);
Texture2D<float4> gEmissive : register(t4);
Texture2D<float4> gSpecular : register(t5);
Texture2D<float4> gIrradiance : register(t6);
Texture2D<float4> gSurface : register(t7);

cbuffer PointRsmResolveConstants : register(b0)
{
    float gNearPlane;
    float gFarPlane;
    uint gGatherDivisor;
    uint gSparseSampling;
}

static const float kRelativeDepthTolerance = 0.015;
static const float kMinDepthTolerance = 0.015;
static const float kMaxDepthTolerance = 0.12;
static const float kMinNormalAlignment = 0.9;
static const float kSpatialFilterRadius = 1.5;
static const float kSparseFilterRadius = 3.0;
static const float kSettledSparseFilterRadius = 2.5;
static const float kSettledHistoryFrames = 8.0;
static const int kFallbackRadius = 2;

float4 sampleCompatibleIrradiance(int2 pixel, int2 dimensions, float depth, float depth_tolerance, float3 normal)
{
    if (any(pixel < 0) || any(pixel >= dimensions))
    {
        return 0.0;
    }

    const int3 coordinates = int3(pixel, 0);
    const float4 surface = gSurface.Load(coordinates);
    const float depth_error = abs(surface.x - depth);
    if (surface.x <= 0.0 || depth_error >= depth_tolerance)
    {
        return 0.0;
    }

    const float alignment = dot(normal, decodeOctahedralNormal(surface.yz));
    const float normal_weight = saturate((alignment - kMinNormalAlignment) / (1.0 - kMinNormalAlignment));
    const float4 irradiance = gIrradiance.Load(coordinates);
    const float depth_weight = 1.0 - depth_error / depth_tolerance;
    const float weight = irradiance.a > 0.0 ? normal_weight * depth_weight : 0.0;
    return float4(irradiance.rgb * weight, weight);
}

float estimateDepthSlope(int2 pixel, int2 axis, int2 dimensions, float depth)
{
    const float before = gDepth.Load(int3(max(pixel - axis, 0), 0));
    const float after = gDepth.Load(int3(min(pixel + axis, dimensions - 1), 0));
    const float backward_slope = depth - before;
    const float forward_slope = after - depth;

    // Keep the smaller same-sign slope so a depth discontinuity cannot set the filter plane.
    return backward_slope * forward_slope > 0.0
        ? sign(backward_slope) * min(abs(backward_slope), abs(forward_slope))
        : 0.0;
}

float4 sampleSpatialIrradiance(int2 tap, int2 dimensions, float2 gather_position, float filter_radius,
    float depth, float depth_tolerance, float3 normal, float device_depth, float2 depth_slope)
{
    const float2 delta = float2(tap) - gather_position;
    const float2 tent = saturate(1.0 - abs(delta) / filter_radius);
    const float weight = tent.x * tent.y;
    const float predicted_depth = gSparseSampling != 0
        ? linearizeDepth(saturate(device_depth + dot(delta, depth_slope)), gNearPlane, gFarPlane)
        : depth;
    return weight > 0.0 ? sampleCompatibleIrradiance(tap, dimensions, predicted_depth, depth_tolerance, normal) * weight : 0.0;
}

float4 pixelShader(float4 position : SV_POSITION) : SV_Target
{
    const int2 pixel = int2(position.xy);
    const int3 coordinates = int3(pixel, 0);
    const float depth = gDepth.Load(coordinates);
    const float3 normal = gWorldNormal.Load(coordinates).xyz;
    const float normal_length_squared = dot(normal, normal);
    if (depth >= 1.0 || normal_length_squared <= 0.0)
    {
        return 0.0;
    }

    const float3 diffuse = calculateSsgiDiffuseReflectance(gBaseColor.Load(coordinates).rgb, gMaterial.Load(coordinates).g,
        gSpecular.Load(coordinates), gEmissive.Load(coordinates).a);
    if (all(diffuse <= 0.0))
    {
        return 0.0;
    }

    uint width, height;
    gSurface.GetDimensions(width, height);
    const int2 dimensions = int2(width, height);
    const float linear_depth = linearizeDepth(depth, gNearPlane, gFarPlane);
    const float depth_tolerance = clamp(linear_depth * kRelativeDepthTolerance, kMinDepthTolerance, kMaxDepthTolerance);
    const float3 unit_normal = normal * rsqrt(normal_length_squared);

    const float2 gather_position = float2(pixel) / gGatherDivisor;
    const int2 center_pixel = int2(floor(gather_position + 0.5));
    float2 depth_slope = 0.0;
    float filter_radius = kSpatialFilterRadius;
    if (gSparseSampling != 0)
    {
        uint full_width, full_height;
        gDepth.GetDimensions(full_width, full_height);
        const int2 full_dimensions = int2(full_width, full_height);
        depth_slope = float2(estimateDepthSlope(pixel, int2(1, 0), full_dimensions, depth),
            estimateDepthSlope(pixel, int2(0, 1), full_dimensions, depth)) * gGatherDivisor;

        // Fresh history needs a wider neighborhood when each light gets roughly one sample per pixel.
        const int2 center = clamp(center_pixel, int2(0, 0), dimensions - 1);
        const float history_length = gIrradiance.Load(int3(center, 0)).a;
        filter_radius = lerp(kSparseFilterRadius, kSettledSparseFilterRadius, smoothstep(1.0, kSettledHistoryFrames, history_length));
    }
    float4 sum = 0.0;
    [unroll]
    for (int y = -1; y <= 1; ++y)
    {
        [unroll]
        for (int x = -1; x <= 1; ++x)
        {
            const int2 tap = center_pixel + int2(x, y);
            sum += sampleSpatialIrradiance(tap, dimensions, gather_position, filter_radius,
                linear_depth, depth_tolerance, unit_normal, depth, depth_slope);
        }
    }
    [branch]
    if (gSparseSampling != 0)
    {
        // Keep the existing depth and normal rejection for the wider filter taps.
        [loop]
        for (int step_index = -2; step_index <= 2; ++step_index)
        {
            sum += sampleSpatialIrradiance(center_pixel + int2(step_index, -2), dimensions, gather_position,
                filter_radius, linear_depth, depth_tolerance, unit_normal, depth, depth_slope);
            sum += sampleSpatialIrradiance(center_pixel + int2(step_index, 2), dimensions, gather_position,
                filter_radius, linear_depth, depth_tolerance, unit_normal, depth, depth_slope);
        }
        [unroll]
        for (int step_index = -1; step_index <= 1; ++step_index)
        {
            sum += sampleSpatialIrradiance(center_pixel + int2(-2, step_index), dimensions, gather_position,
                filter_radius, linear_depth, depth_tolerance, unit_normal, depth, depth_slope);
            sum += sampleSpatialIrradiance(center_pixel + int2(2, step_index), dimensions, gather_position,
                filter_radius, linear_depth, depth_tolerance, unit_normal, depth, depth_slope);
        }
    }

    // Search slightly farther when a silhouette leaves no compatible filter taps.
    if (sum.a <= 0.0)
    {
        [loop]
        for (int y = -kFallbackRadius; y <= kFallbackRadius; ++y)
        {
            [loop]
            for (int x = -kFallbackRadius; x <= kFallbackRadius; ++x)
            {
                const int2 tap = center_pixel + int2(x, y);
                const float2 delta = float2(tap) - gather_position;
                const float spatial_weight = rcp(1.0 + dot(delta, delta));
                sum += sampleCompatibleIrradiance(tap, dimensions, linear_depth, depth_tolerance, unit_normal) * spatial_weight;
            }
        }
    }

    const float3 irradiance = sum.a > 0.0 ? sum.rgb / sum.a : 0.0;
    return float4(irradiance * diffuse, 1.0);
}
