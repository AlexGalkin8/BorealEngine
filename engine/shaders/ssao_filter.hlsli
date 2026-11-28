#include "space_transform.hlsli"
#include "ssao_constants.hlsli"

Texture2D<float> gAmbientVisibility : register(t0);
Texture2D<float> gDepth : register(t1);
Texture2D<float4> gWorldNormal : register(t2);

static const float kPlaneDistance = 0.04;
static const int kKernelRadius = 2;
static const float kSpatialWeights[5] = { 1.0, 4.0, 6.0, 4.0, 1.0 };

float calculateFilterWeight(float3 center_position, float3 center_normal, float3 sample_position,
    float3 sample_normal, float inverse_sample_normal_length, int2 offset)
{
    // A tangent-plane test preserves sloped surfaces and suppresses filtering across depth discontinuities.
    const float plane_distance = abs(dot(sample_position - center_position, center_normal));
    const float depth_weight = 1.0 - smoothstep(0.0, kPlaneDistance, plane_distance);
    const float normal_alignment = dot(center_normal, sample_normal) * inverse_sample_normal_length;
    const float normal_weight = smoothstep(0.75, 0.95, normal_alignment);
    const float spatial_weight = kSpatialWeights[offset.x + kKernelRadius] * kSpatialWeights[offset.y + kKernelRadius];
    return spatial_weight * depth_weight * normal_weight;
}

float resolveFilteredVisibility(float visibility, float weight_sum)
{
    // The center sample contributes a positive weight.
    return pow(saturate(visibility / weight_sum), gVisibilityPower);
}

float filterAmbientVisibility(int2 pixel, uint2 dimensions)
{
    const float depth = gDepth.Load(int3(pixel, 0));
    const float3 normal = gWorldNormal.Load(int3(pixel, 0)).xyz;
    const float normal_length_squared = dot(normal, normal);
    if (depth >= 1.0 || normal_length_squared <= 0.0)
    {
        return 1.0;
    }

    const float3 center_normal = normal * rsqrt(normal_length_squared);
    const float3 center = reconstructWorldPosition(getPixelCenter(pixel), depth, dimensions, gInverseViewProjection);
    float visibility = 0.0;
    float weight_sum = 0.0;

    [loop]
    for (int y = -kKernelRadius; y <= kKernelRadius; ++y)
    {
        [loop]
        for (int x = -kKernelRadius; x <= kKernelRadius; ++x)
        {
            const int2 sample_pixel = pixel + int2(x, y);
            if (any(sample_pixel < 0) || any(sample_pixel >= int2(dimensions)))
            {
                continue;
            }

            const int3 coordinates = int3(sample_pixel, 0);
            const float sample_depth = gDepth.Load(coordinates);
            const float3 sample_normal = gWorldNormal.Load(coordinates).xyz;
            const float sample_normal_length_squared = dot(sample_normal, sample_normal);
            if (sample_depth >= 1.0 || sample_normal_length_squared <= 0.0)
            {
                continue;
            }

            const float3 sample_position = reconstructWorldPosition(getPixelCenter(sample_pixel),
                sample_depth, dimensions, gInverseViewProjection);
            const float weight = calculateFilterWeight(center, center_normal, sample_position, sample_normal,
                rsqrt(sample_normal_length_squared), int2(x, y));
            visibility += gAmbientVisibility.Load(coordinates) * weight;
            weight_sum += weight;
        }
    }

    return resolveFilteredVisibility(visibility, weight_sum);
}
