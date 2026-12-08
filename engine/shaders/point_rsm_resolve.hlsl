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
}

static const float kRelativeDepthTolerance = 0.015;
static const float kMinDepthTolerance = 0.015;
static const float kMaxDepthTolerance = 0.12;
static const float kMinNormalAlignment = 0.9;
static const float kSpatialFilterRadius = 1.5;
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
    float4 sum = 0.0;
    [unroll]
    for (int y = -1; y <= 1; ++y)
    {
        [unroll]
        for (int x = -1; x <= 1; ++x)
        {
            const int2 tap = center_pixel + int2(x, y);
            const float2 tent = saturate(1.0 - abs(float2(tap) - gather_position) / kSpatialFilterRadius);
            const float spatial_weight = tent.x * tent.y;
            if (spatial_weight > 0.0)
            {
                sum += sampleCompatibleIrradiance(tap, dimensions, linear_depth, depth_tolerance, unit_normal) * spatial_weight;
            }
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
