#include "fullscreen_triangle.hlsli"
#include "hemisphere_sampling.hlsli"
#include "normal_encoding.hlsli"
#include "shader_constants.hlsli"
#include "static_samplers.hlsli"

TextureCube<float> gLightDepth : register(t0);
TextureCube<float4> gReflectance : register(t1);
TextureCube<float2> gNormal : register(t2);

cbuffer PointRsmConstants : register(b0)
{
    float3 gLightPosition;
    float gLightRadius;
    float3 gLightGain;
    float gNearPlane;
    uint gSampleCount;
    uint gSamplePhase;
}

static const float kGoldenAngleFraction = 0.38196601125;

float3 sampleSphereDirection(float sample_index)
{
    const uint kFramesPerJitterPhase = 8u;
    const float y = 1.0 - 2.0 * ((sample_index + 0.5) / gSampleCount);
    const float radius = sqrt(saturate(1.0 - y * y));
    float sine, cosine;
    sincos(2.0 * kPi * frac(sample_index * kGoldenAngleFraction), sine, cosine);
    const float3 direction = float3(radius * cosine, y, radius * sine);
    const uint phase = (gSamplePhase + uint(sample_index) % kFramesPerJitterPhase) / kFramesPerJitterPhase;
    if (phase == 0)
    {
        return direction;
    }

    // Move each emitter within its angular footprint so its shadow edge can be integrated over time.
    const float kJitterFootprintFraction = 0.42;
    const float azimuth = 2.0 * kPi * frac((sample_index - float(phase)) * kGoldenAngleFraction);
    const float fraction = frac(float(reversebits(phase)) * (1.0 / 4294967296.0) + sample_index * kGoldenAngleFraction);
    const float jitter_radius = kJitterFootprintFraction * sqrt(4.0 * fraction / gSampleCount);
    float jitter_sine, jitter_cosine;
    sincos(azimuth, jitter_sine, jitter_cosine);
    const float3 tangent = float3(-sine, 0.0, cosine);
    const float3 bitangent = cross(direction, tangent);
    return normalize(direction + jitter_radius * (tangent * jitter_cosine + bitangent * jitter_sine));
}

float reconstructRsmLightDistance(float3 ray, float depth)
{
    const float3 abs_ray = abs(ray);
    const float face_z = linearizeDepth(depth, gNearPlane, gLightRadius);
    return face_z / max(abs_ray.x, max(abs_ray.y, abs_ray.z));
}

float4 sampleRsmVisibilityTap(float3 center_ray, float3 center_offset, float3 center_normal, float footprint_over_pi, uint index, uint tap)
{
    const float kMinNormalAlignment = 0.9;
    const float kPlaneToleranceFraction = 0.15;
    float3 tangent, bitangent;
    buildOrthonormalBasis(center_ray, tangent, bitangent);
    const float angle = 2.0 * kPi * frac(index * kGoldenAngleFraction + tap * 0.25);
    float sine, cosine;
    sincos(angle, sine, cosine);
    // Four equally weighted taps at the RMS radius of the solid-angle footprint.
    const float3 ray = normalize(center_ray + sqrt(2.0 / gSampleCount) * (tangent * cosine + bitangent * sine));
    const float depth = gLightDepth.SampleLevel(gPointClampSampler, ray, 0.0);
    if (depth >= 1.0)
    {
        return 0.0;
    }

    const float3 offset = ray * reconstructRsmLightDistance(ray, depth);
    const float3 delta = offset - center_offset;
    // Keep depth discontinuities and unrelated surfaces from replacing the original emitter.
    if (dot(delta, delta) > footprint_over_pi || abs(dot(delta, center_normal)) > sqrt(footprint_over_pi) * kPlaneToleranceFraction)
    {
        return 0.0;
    }

    const float3 normal = decodeOctahedralNormal(gNormal.SampleLevel(gPointClampSampler, ray, 0.0));
    return dot(center_normal, normal) >= kMinNormalAlignment ? float4(gLightPosition + offset, 1.0) : 0.0;
}

float4 pixelShader(float4 position : SV_POSITION) : SV_Target
{
    const uint index = uint(position.x) % gSampleCount;
    const uint row = uint(position.y);
    const float3 ray = sampleSphereDirection(float(index));
    const float depth = gLightDepth.SampleLevel(gPointClampSampler, ray, 0.0);
    if (depth >= 1.0)
    {
        return 0.0;
    }

    const float distance = reconstructRsmLightDistance(ray, depth);
    const float distance_squared = distance * distance;
    const float3 offset = ray * distance;
    const float cutoff = saturate(1.0 - distance_squared / (gLightRadius * gLightRadius));
    const float3 reflectance = gReflectance.SampleLevel(gPointClampSampler, ray, 0.0).rgb;
    if (cutoff == 0.0 || all(reflectance == 0.0))
    {
        return 0.0;
    }

    const float2 encoded_normal = gNormal.SampleLevel(gPointClampSampler, ray, 0.0);
    const float3 normal = decodeOctahedralNormal(encoded_normal);
    const float incidence = saturate(dot(normal, -ray));
    if (incidence <= 0.0)
    {
        return 0.0;
    }

    // Each ray represents the same solid angle. Incident cosine and inverse-square terms cancel with the patch area.
    const float solid_angle = (4.0 * kPi) / gSampleCount;
    const float footprint_over_pi = solid_angle * distance_squared / (kPi * max(incidence, 0.1));
    if (row == 0)
    {
        return float4(gLightPosition + offset, footprint_over_pi);
    }
    if (row >= 2)
    {
        return sampleRsmVisibilityTap(ray, offset, normal, footprint_over_pi, index, row - 2);
    }

    // Store the normal as an integer exactly representable in a 32-bit float.
    const uint2 encoded = uint2(round(saturate(0.5 * encoded_normal + 0.5) * 1023.0));
    const uint packed_normal = encoded.x | (encoded.y << 10);
    const float near_light_window = distance_squared / max(distance_squared, 0.01);
    return float4(gLightGain * reflectance * (solid_angle * cutoff * cutoff * near_light_window), float(packed_normal));
}
