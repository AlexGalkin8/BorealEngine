#ifndef BOREAL_SCREEN_SPACE_TRACE_HLSLI
#define BOREAL_SCREEN_SPACE_TRACE_HLSLI

#include "common/space_transform.hlsli"

static const uint kScreenRefinementSteps = 5;
static const float kScreenHitThickness = 0.03;
static const float kDiffuseTraceStep = 0.1;

float screenEdgeDistance(float2 uv)
{
    const float2 edge = min(uv, 1.0 - uv);
    return min(edge.x, edge.y);
}

struct ScreenSpaceTraceView
{
    float4x4 view_projection;
    float2 dimensions;
    float near_plane;
    float far_plane;
};

struct ScreenSpaceProbe
{
    float2 uv;
    float depth_delta;
    bool has_surface;
};

struct ScreenSpaceHit
{
    float2 uv;
    float distance;
    float depth_delta;
};

// The return value indicates that the probe is inside the frustum. has_surface distinguishes geometry from background.
bool sampleScreenSpaceDepth(Texture2D<float> depth_texture, ScreenSpaceTraceView trace_view, float3 position, out ScreenSpaceProbe probe)
{
    probe = (ScreenSpaceProbe)0;
    const float4 clip = mul(trace_view.view_projection, float4(position, 1.0));
    if (clip.w <= 0.0)
    {
        return false;
    }

    const float3 ndc = perspectiveDivide(clip);
    probe.uv = ndcToUv(ndc.xy);
    if (any(probe.uv < 0.0) || any(probe.uv >= 1.0) || ndc.z < 0.0 || ndc.z > 1.0)
    {
        return false;
    }

    const int2 pixel = int2(probe.uv * trace_view.dimensions);
    const float surface_depth = depth_texture.Load(int3(pixel, 0));
    probe.has_surface = surface_depth < 1.0;
    if (probe.has_surface)
    {
        // Perspective clip W is view-space Z for this projection.
        probe.depth_delta = clip.w - linearizeDepth(surface_depth, trace_view.near_plane, trace_view.far_plane);
    }
    return true;
}

bool refineScreenSpaceHit(Texture2D<float> depth_texture, ScreenSpaceTraceView trace_view, float3 ray_origin, float3 ray_direction,
    float front_distance, float back_distance, ScreenSpaceProbe back_probe, uint refinement_steps, float hit_thickness, out ScreenSpaceHit hit)
{
    hit = (ScreenSpaceHit)0;
    // Keep one end of the interval in front of visible geometry and the other end at or behind it.
    for (uint step = 0; step < refinement_steps; ++step)
    {
        const float distance = (front_distance + back_distance) * 0.5;
        ScreenSpaceProbe probe;
        if (!sampleScreenSpaceDepth(depth_texture, trace_view, ray_origin + ray_direction * distance, probe) || !probe.has_surface)
        {
            return false;
        }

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

    // A jump across a silhouette can also change the sign, so require the refined probe to be close to the surface.
    if (back_probe.depth_delta > hit_thickness)
    {
        return false;
    }

    hit.uv = back_probe.uv;
    hit.distance = back_distance;
    hit.depth_delta = back_probe.depth_delta;
    return true;
}

#endif
