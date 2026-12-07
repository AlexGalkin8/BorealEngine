#ifndef BOREAL_SCREEN_SPACE_FILTER_HLSLI
#define BOREAL_SCREEN_SPACE_FILTER_HLSLI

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

#endif
