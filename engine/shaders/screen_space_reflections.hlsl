#include "fullscreen_triangle.hlsli"
#include "screen_space_noise.hlsli"
#include "screen_space_trace.hlsli"
#include "fidelityfx_sssr_trace.hlsli"
#include "normal_encoding.hlsli"

Texture2D<float> gDepth : register(t0);
Texture2D<float4> gWorldNormal : register(t1);
Texture2D<float2> gMaterial : register(t2);
Texture2D<float> gDepthPyramid : register(t3);
Texture2D<float2> gGeometricNormal : register(t4);

cbuffer ReflectionConstants : register(b0)
{
    float4x4 gInverseViewProjection;
    float4x4 gViewProjection;
    float3 gCameraPosition;
    float gNearPlane;
    float gFarPlane;
    float gMaxTraceDistance;
    uint gNoisePattern;
    uint gStepCount;
    uint gPyramidMips;
}

struct ReflectionHit
{
    float2 uv;
    float distance;
    float confidence;
    float depth_error;
};

static const float kOriginBias = 0.01;
static const float kAutoStepLength = 0.05;
static const float kDistanceFadeStartFraction = 0.75;

static const float kHitThickness = 0.03;
static const float kDepthFadeStart = kHitThickness * 0.5;
static const uint kRefinementSteps = 5;

ReflectionHit traceReflection(float3 world_position, float3 world_normal, float roughness_weight, float2 dimensions, int2 receiver_pixel)
{
    const float3 to_camera = normalize(gCameraPosition - world_position);
    const float3 normal = normalize(world_normal);
    const float3 ray_direction = reflect(-to_camera, normal);
    const float3 ray_origin = world_position + normal * kOriginBias;
    const ScreenSpaceTraceView trace_view = { gViewProjection, dimensions, gNearPlane, gFarPlane };
    if (gPyramidMips != 0)
    {
        ScreenSpaceHit hit;
        if (traceFidelityFxSssr(gDepthPyramid, trace_view, gPyramidMips, ray_origin, ray_direction, gMaxTraceDistance, hit) &&
            hit.depth_delta <= kHitThickness)
        {
            const int2 hit_pixel = int2(hit.uv * dimensions);
            const float3 hit_normal = decodeOctahedralNormal(gGeometricNormal.Load(int3(hit_pixel, 0)));
            if (any(hit_pixel != receiver_pixel) && dot(hit_normal, ray_direction) < 0.0)
            {
                const float2 edge = min(hit.uv, 1.0 - hit.uv);
                const float edge_weight = smoothstep(0.0, 0.05, min(edge.x, edge.y));
                const float depth_weight = 1.0 - smoothstep(kDepthFadeStart, kHitThickness, hit.depth_delta);
                const float distance_weight = 1.0 - smoothstep(gMaxTraceDistance * kDistanceFadeStartFraction, gMaxTraceDistance, hit.distance);
                const ReflectionHit reflection = { hit.uv, hit.distance, roughness_weight * edge_weight * depth_weight * distance_weight,
                    hit.depth_delta };
                return reflection;
            }
        }
        return (ReflectionHit)0;
    }
    const bool automatic_steps = gStepCount == 0;
    const uint max_steps = automatic_steps ? uint(ceil(gMaxTraceDistance / kAutoStepLength)) : gStepCount;
    // Keep a nearby probe to bracket hits when the manual spacing is coarse.
    const float first_probe_distance = min(gMaxTraceDistance / float(max_steps), kAutoStepLength);
    const float step_length = automatic_steps ? kAutoStepLength : (gMaxTraceDistance - first_probe_distance) / float(max(1u, max_steps - 1u));
    const float distance_fade_start = gMaxTraceDistance * kDistanceFadeStartFraction;
    const float probe_phase = sampleScreenSpaceNoise(receiver_pixel, gNoisePattern) - 0.5;
    float previous_distance = 0.0;
    bool previous_sample_in_front = false;

    for (uint step = 1; step <= max_steps; ++step)
    {
        const bool end_of_trace = step == max_steps;
        const float nominal_distance = automatic_steps ? float(step) * kAutoStepLength :
            first_probe_distance + float(step - 1) * step_length;
        float distance = end_of_trace ? gMaxTraceDistance : min(nominal_distance, gMaxTraceDistance);
        if (step > 1 && !end_of_trace)
        {
            // Keep the near-origin guard and trace endpoint fixed when shifting the interior probes.
            distance += probe_phase * min(step_length, gMaxTraceDistance - distance);
        }
        ScreenSpaceProbe probe;
        if (!sampleScreenSpaceDepth(gDepth, trace_view, ray_origin + ray_direction * distance, probe))
            break;

        if (previous_sample_in_front && probe.has_surface && probe.depth_delta >= 0.0)
        {
            ScreenSpaceHit hit;
            if (refineScreenSpaceHit(gDepth, trace_view, ray_origin, ray_direction,
                previous_distance, distance, probe, kRefinementSteps, kHitThickness, hit))
            {
                const float2 edge = min(hit.uv, 1.0 - hit.uv);
                const float edge_weight = smoothstep(0.0, 0.05, min(edge.x, edge.y));
                // Fade marginal hits toward the environment before reaching either trace limit.
                const float depth_weight = 1.0 - smoothstep(kDepthFadeStart, kHitThickness, hit.depth_delta);
                const float distance_weight = 1.0 - smoothstep(distance_fade_start, gMaxTraceDistance, hit.distance);
                const float confidence = roughness_weight * edge_weight * depth_weight * distance_weight;
                const ReflectionHit reflection = { hit.uv, hit.distance, confidence, hit.depth_delta };
                return reflection;
            }
        }

        previous_sample_in_front = probe.has_surface && probe.depth_delta < 0.0;
        previous_distance = distance;
    }

    return (ReflectionHit)0;
}

float4 pixelShader(float4 position : SV_POSITION) : SV_Target
{
    const int3 pixel = int3(int2(position.xy), 0);
    const float depth = gDepth.Load(pixel);
    if (depth >= 1.0)
        return 0.0;

    const float roughness = gMaterial.Load(pixel).r;
    const float roughness_weight = 1.0 - smoothstep(0.25, 0.55, roughness);
    if (roughness_weight <= 0.0)
        return 0.0;

    uint width, height;
    gDepth.GetDimensions(width, height);
    const float2 dimensions = float2(width, height);
    const float3 world_position = reconstructWorldPosition(position.xy, depth, dimensions, gInverseViewProjection);
    const float3 world_normal = gWorldNormal.Load(pixel).xyz;
    const ReflectionHit hit = traceReflection(world_position, world_normal, roughness_weight, dimensions, pixel.xy);
    return float4(hit.uv, hit.distance, hit.confidence);
}
