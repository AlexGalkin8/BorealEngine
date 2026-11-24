#include "fullscreen_triangle.hlsli"
#include "space_transform.hlsli"

Texture2D<float> gDepth : register(t0);
Texture2D<float4> gWorldNormal : register(t1);

cbuffer AmbientOcclusion : register(b0)
{
    float4x4 gInverseViewProjection;
    float4x4 gViewProjection;
}

static const float kRadius = 0.35;
static const float kNormalBias = 0.12;
static const float kStrength = 2.0;
static const uint kSampleCount = 12;
static const float3 kHemisphereSamples[kSampleCount] =
{
    float3( 0.30,  0.00, 0.14), float3( 0.00,  0.30, 0.14),
    float3(-0.30,  0.00, 0.14), float3( 0.00, -0.30, 0.14),
    float3( 0.46,  0.46, 0.29), float3(-0.46,  0.46, 0.29),
    float3(-0.46, -0.46, 0.29), float3( 0.46, -0.46, 0.29),
    float3( 0.82,  0.00, 0.48), float3( 0.00,  0.82, 0.48),
    float3(-0.82,  0.00, 0.48), float3( 0.00, -0.82, 0.48)
};

float calculateAmbientVisibility(int2 pixel, uint2 dimensions, float3 world_position, float3 world_normal)
{
    // Build the hemisphere from world axes so camera movement does not rotate the sample pattern.
    const float3 axis = abs(world_normal.y) < 0.99 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
    const float3 tangent = normalize(cross(axis, world_normal));
    const float3 bitangent = cross(world_normal, tangent);
    const float radius_squared = kRadius * kRadius;
    float occlusion = 0.0;

    [unroll]
    for (uint index = 0; index < kSampleCount; ++index)
    {
        const float3 offset = kHemisphereSamples[index];
        const float3 direction = tangent * offset.x + bitangent * offset.y + world_normal * offset.z;
        const float4 clip = mul(gViewProjection, float4(world_position + kRadius * direction, 1.0));
        if (clip.w <= 0.0 || clip.z <= 0.0 || clip.z >= clip.w)
        {
            continue;
        }

        const float3 ndc = homogeneousToCartesian(clip);
        const float2 uv = ndcToUv(ndc.xy);
        if (any(uv < 0.0) || any(uv >= 1.0))
        {
            continue;
        }

        const int2 sample_pixel = int2(uv * dimensions);
        const float sample_depth = gDepth.Load(int3(sample_pixel, 0));
        if (all(sample_pixel == pixel) || sample_depth >= ndc.z)
        {
            continue;
        }

        const float3 sample_position = reconstructWorldPosition(float2(sample_pixel) + 0.5,
            sample_depth, dimensions, gInverseViewProjection);
        const float3 delta = sample_position - world_position;
        const float distance_squared = dot(delta, delta);
        const float cosine = dot(delta, world_normal) * rsqrt(max(distance_squared, 1e-8));
        const float range_weight = saturate(1.0 - distance_squared / radius_squared);
        occlusion += saturate((cosine - kNormalBias) / (1.0 - kNormalBias)) * range_weight;
    }

    return saturate(1.0 - occlusion * (kStrength / kSampleCount));
}

float pixelShader(float4 position : SV_POSITION) : SV_Target
{
    const int3 coordinates = int3(int2(position.xy), 0);
    const float depth = gDepth.Load(coordinates);
    const float3 normal = gWorldNormal.Load(coordinates).xyz;
    const float normal_length_squared = dot(normal, normal);
    if (depth >= 1.0 || normal_length_squared <= 0.0)
    {
        return 1.0;
    }

    uint width, height;
    gDepth.GetDimensions(width, height);
    const float3 world_position = reconstructWorldPosition(position.xy, depth, float2(width, height), gInverseViewProjection);
    return calculateAmbientVisibility(coordinates.xy, uint2(width, height), world_position,
        normal * rsqrt(normal_length_squared));
}
