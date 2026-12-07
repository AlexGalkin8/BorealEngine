#include "fullscreen_triangle.hlsli"

Texture2D<float> gDepth : register(t0);
Texture2D<float4> gWorldNormal : register(t1);
Texture2D<float2> gMaterial : register(t2);

cbuffer ReflectionConstants : register(b0)
{
    float4x4 gInverseViewProjection;
    float4x4 gViewProjection;
    float3 gCameraPosition;
    float gNearPlane;
    float gFarPlane;
    float gMaxTraceDistance;
}

struct ReflectionHit
{
    float2 uv;
    float distance;
    float confidence;
    float depth_error;
};

static const float kOriginBias = 0.01;
static const float kStepLength = 0.05;
static const float kDistanceFadeStartFraction = 0.75;

static const float kHitThickness = 0.03;
static const float kDepthFadeStart = kHitThickness * 0.5;
static const uint kRefinementSteps = 5;

struct ReflectionProbe
{
    float2 uv;
    float depth_delta;
    bool has_surface;
};

bool sampleReflectionProbe(float3 position, float2 dimensions, out ReflectionProbe probe)
{
    probe = (ReflectionProbe)0;
    const float4 clip = mul(gViewProjection, float4(position, 1.0));
    if (clip.w <= 0.0)
        return false;

    const float3 ndc = perspectiveDivide(clip);
    probe.uv = ndcToUv(ndc.xy);
    if (any(probe.uv < 0.0) || any(probe.uv >= 1.0) || ndc.z < 0.0 || ndc.z > 1.0)
        return false;

    const int2 pixel = int2(probe.uv * dimensions);
    const float surface_depth = gDepth.Load(int3(pixel, 0));
    probe.has_surface = surface_depth < 1.0;
    if (probe.has_surface)
    {
        // Perspective clip W is the probe's view-space Z in the current projection.
        probe.depth_delta = clip.w - linearizeDepth(surface_depth, gNearPlane, gFarPlane);
    }
    return true;
}

ReflectionHit refineReflectionHit(float3 ray_origin, float3 ray_direction, float2 dimensions,
    float front_distance, float back_distance, ReflectionProbe back_probe)
{
    for (uint step = 0; step < kRefinementSteps; ++step)
    {
        const float distance = (front_distance + back_distance) * 0.5;
        ReflectionProbe probe;
        if (!sampleReflectionProbe(ray_origin + ray_direction * distance, dimensions, probe) || !probe.has_surface)
            return (ReflectionHit)0;

        if (probe.depth_delta < 0.0)
        {
            front_distance = distance;
        }
        else
        {
            back_distance = distance;
            back_probe = probe;
        }
    }

    if (back_probe.depth_delta > kHitThickness)
        return (ReflectionHit)0;

    const ReflectionHit hit = { back_probe.uv, back_distance, 1.0, back_probe.depth_delta };
    return hit;
}

ReflectionHit traceReflection(float3 world_position, float3 world_normal, float roughness_weight, float2 dimensions)
{
    const float3 to_camera = normalize(gCameraPosition - world_position);
    const float3 normal = normalize(world_normal);
    const float3 ray_direction = reflect(-to_camera, normal);
    const float3 ray_origin = world_position + normal * kOriginBias;
    const uint max_steps = uint(ceil(gMaxTraceDistance / kStepLength));
    const float distance_fade_start = gMaxTraceDistance * kDistanceFadeStartFraction;
    float previous_distance = 0.0;
    bool previous_sample_in_front = false;

    for (uint step = 1; step <= max_steps; ++step)
    {
        const float distance = min(float(step) * kStepLength, gMaxTraceDistance);
        ReflectionProbe probe;
        if (!sampleReflectionProbe(ray_origin + ray_direction * distance, dimensions, probe))
            break;

        if (previous_sample_in_front && probe.has_surface && probe.depth_delta >= 0.0)
        {
            ReflectionHit hit = refineReflectionHit(ray_origin, ray_direction, dimensions, previous_distance, distance, probe);
            if (hit.confidence > 0.0)
            {
                const float2 edge = min(hit.uv, 1.0 - hit.uv);
                const float edge_weight = smoothstep(0.0, 0.05, min(edge.x, edge.y));
                // Fade marginal hits toward the environment before reaching either trace limit.
                const float depth_weight = 1.0 - smoothstep(kDepthFadeStart, kHitThickness, hit.depth_error);
                const float distance_weight = 1.0 - smoothstep(distance_fade_start, gMaxTraceDistance, hit.distance);
                hit.confidence = roughness_weight * edge_weight * depth_weight * distance_weight;
                return hit;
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
    const ReflectionHit hit = traceReflection(world_position, world_normal, roughness_weight, dimensions);
    return float4(hit.uv, hit.distance, hit.confidence);
}
