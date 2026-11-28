#include "shader_constants.hlsli"
#include "space_transform.hlsli"
#include "ssao_constants.hlsli"

Texture2D<float> gDepth : register(t0);
Texture2D<float4> gWorldNormal : register(t1);

static const float kNormalBias = 0.12;
static const float kStrength = 2.0;
static const float kViewportFadePixels = 16.0;
static const uint kSampleCount = 32;
// Stagger azimuth, elevation and radius to avoid repeated projected silhouettes.
static const float3 kHemisphereSamples[kSampleCount] =
{
    float3( 0.1519,  0.0000,  0.0191), float3(-0.0918,  0.0841,  0.1063),
    float3( 0.0064, -0.0732,  0.1613), float3( 0.1027,  0.1339,  0.0934),
    float3(-0.1241, -0.0219,  0.1682), float3( 0.1885, -0.1199,  0.0496),
    float3(-0.0478,  0.1777,  0.1675), float3(-0.0466, -0.0898,  0.2502),
    float3( 0.2350,  0.0858,  0.1505), float3(-0.1668,  0.0688,  0.2582),
    float3( 0.1379, -0.2947,  0.0947), float3( 0.0781,  0.2491,  0.2530),
    float3(-0.1113, -0.0645,  0.3671), float3( 0.3400, -0.0747,  0.2262),
    float3(-0.1385,  0.1970,  0.3706), float3(-0.0569, -0.4394,  0.1553),
    float3( 0.2648,  0.2232,  0.3573), float3(-0.1470,  0.0061,  0.5054),
    float3( 0.3228, -0.3213,  0.3183), float3(-0.0139,  0.3015,  0.5018),
    float3(-0.3658, -0.4384,  0.2310), float3( 0.4316,  0.0581,  0.4784),
    float3(-0.1206,  0.0839,  0.6622), float3( 0.1248, -0.5546,  0.4258),
    float3( 0.1788,  0.3120,  0.6499), float3(-0.6724, -0.2145,  0.3215),
    float3( 0.4770, -0.2204,  0.6151), float3(-0.0407,  0.0972,  0.8361),
    float3(-0.2317, -0.6442,  0.5481), float3( 0.3637,  0.1911,  0.8138),
    float3(-0.8171,  0.2154,  0.4267), float3( 0.3320, -0.5163,  0.7667)
};

float interleavedGradientNoise(int2 pixel)
{
    return frac(52.9829189 * frac(dot(float2(pixel), float2(0.06711056, 0.00583715))));
}

float calculateAmbientVisibility(int2 pixel, uint2 dimensions, float3 world_position, float3 world_normal)
{
    // Build the hemisphere from world axes so camera movement does not rotate the sample pattern.
    const float3 axis = abs(world_normal.y) < 0.99 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
    const float3 tangent = normalize(cross(axis, world_normal));
    const float3 bitangent = cross(world_normal, tangent);
    // Rotate the kernel per pixel so the blur receives fine noise instead of repeated contours.
    const float noise = interleavedGradientNoise(pixel);
    float rotation_sine, rotation_cosine;
    sincos(noise * (2.0 * kPi), rotation_sine, rotation_cosine);
    const float3 rotated_tangent = tangent * rotation_cosine + bitangent * rotation_sine;
    const float3 rotated_bitangent = bitangent * rotation_cosine - tangent * rotation_sine;
    const float radius_squared = gRadius * gRadius;
    const float2 pixel_center = getPixelCenter(pixel);
    const float2 pixel_to_edge = min(pixel_center, dimensions - pixel_center);
    float occlusion = 0.0;

    [loop]
    for (uint index = 0; index < kSampleCount; ++index)
    {
        const float3 offset = kHemisphereSamples[index];
        const float3 direction = rotated_tangent * offset.x + rotated_bitangent * offset.y + world_normal * offset.z;
        const float4 clip = mul(gViewProjection, float4(world_position + gRadius * direction, 1.0));
        if (clip.w <= 0.0 || clip.z <= 0.0 || clip.z >= clip.w)
        {
            continue;
        }

        const float3 ndc = perspectiveDivide(clip);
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

        const float3 sample_position = reconstructWorldPosition(getPixelCenter(sample_pixel),
            sample_depth, dimensions, gInverseViewProjection);
        const float3 delta = sample_position - world_position;
        const float distance_squared = dot(delta, delta);
        const float cosine = dot(delta, world_normal) * rsqrt(max(distance_squared, 1e-8));
        const float range_weight = saturate(1.0 - distance_squared / radius_squared);
        const float normal_weight = saturate((cosine - kNormalBias) / (1.0 - kNormalBias));
        // Fade before the probe leaves the viewport, where depth data is unavailable.
        const float2 sample_position_screen = uv * dimensions;
        const float2 sample_to_edge = min(sample_position_screen, dimensions - sample_position_screen);
        const float2 edge_distance = min(pixel_to_edge, sample_to_edge);
        const float edge_weight = smoothstep(0.0, kViewportFadePixels, min(edge_distance.x, edge_distance.y));
        occlusion += normal_weight * range_weight * edge_weight;
    }

    return saturate(1.0 - occlusion * (kStrength / kSampleCount));
}

float evaluateAmbientVisibility(int2 pixel, uint2 dimensions)
{
    const int3 coordinates = int3(pixel, 0);
    const float depth = gDepth.Load(coordinates);
    const float3 normal = gWorldNormal.Load(coordinates).xyz;
    const float normal_length_squared = dot(normal, normal);
    if (depth >= 1.0 || normal_length_squared <= 0.0)
    {
        return 1.0;
    }

    const float3 world_position = reconstructWorldPosition(getPixelCenter(pixel), depth, dimensions, gInverseViewProjection);
    return calculateAmbientVisibility(pixel, dimensions, world_position, normal * rsqrt(normal_length_squared));
}
