#include "shared/diffuse.hlsli"
#include "lighting/indirect/raytraced_gi.hlsli"
#include "common/normal_encoding.hlsli"
#include "common/screenspace/screen_space_trace.hlsli"
#include "common/screenspace/fidelityfx_sssr_trace.hlsli"

Texture2D<float> gDepth : register(t0);
Texture2D<float4> gGeometricNormal : register(t1);
Texture2D<float> gDepthPyramid : register(t2);
RWStructuredBuffer<RayTracingRay> gRays : register(u0);
RWStructuredBuffer<SoftwareGiScreenHit> gScreenHits : register(u1);

ConstantBuffer<DiffuseScreenTraceConstants> gTrace : register(b0);

// Use the same depth crossing and refinement criteria as the standalone SSGI pass.
static const float kMinEdgeDistance = 0.02;

// The linear and hierarchical tracers use the same rejection test before skipping the world ray.
SoftwareGiScreenHit resolveDiffuseHit(ScreenSpaceHit hit, uint2 receiver, float3 direction, uint2 full_size)
{
    const uint2 pixel = min(uint2(hit.uv * float2(full_size)), full_size - 1u);
    const float4 surface = gGeometricNormal.Load(int3(pixel, 0));
    const float3 normal = decodeOctahedralNormal(surface.xy);
    if (surface.w == 0.0 && any(pixel != receiver) && dot(normal, direction) < 0.0 &&
        screenEdgeDistance(hit.uv) >= kMinEdgeDistance && hit.depth_delta <= kScreenHitThickness * 0.5)
    {
        SoftwareGiScreenHit result = { pixel.y * full_size.x + pixel.x, hit.distance };
        return result;
    }
    SoftwareGiScreenHit miss = { kRayTracingMiss, 0.0 };
    return miss;
}

SoftwareGiScreenHit traceScreenRay(RayTracingRay ray, uint2 receiver, ScreenSpaceTraceView view, uint2 full_size)
{
    SoftwareGiScreenHit miss = { kRayTracingMiss, 0.0 };
    if (ray.max_t <= 0.0)
    {
        return miss;
    }
    ScreenSpaceProbe origin;
    if (!sampleScreenSpaceDepth(gDepth, view, ray.origin, origin) || !origin.has_surface || origin.depth_delta >= 0.0)
    {
        return miss;
    }
    const float max_distance = min(gTrace.max_distance, ray.max_t);
    if (gTrace.pyramid_mips != 0)
    {
        ScreenSpaceHit hit;
        if (traceFidelityFxSssr(gDepthPyramid, view, gTrace.pyramid_mips, ray.origin, ray.direction, max_distance, hit))
        {
            return resolveDiffuseHit(hit, receiver, ray.direction, full_size);
        }
        return miss;
    }
    const uint steps = uint(ceil(max_distance / kDiffuseTraceStep));
    float previous_distance = 0.0;
    for (uint step = 1; step <= steps; ++step)
    {
        const float distance = min(float(step) * kDiffuseTraceStep, max_distance);
        ScreenSpaceProbe probe;
        if (!sampleScreenSpaceDepth(gDepth, view, ray.origin + ray.direction * distance, probe) || !probe.has_surface)
        {
            // The screen cannot establish visibility through an uncovered interval.
            return miss;
        }
        if (probe.depth_delta >= 0.0)
        {
            ScreenSpaceHit hit;
            if (refineScreenSpaceHit(gDepth, view, ray.origin, ray.direction,
                previous_distance, distance, probe, kScreenRefinementSteps, kScreenHitThickness, hit))
            {
                return resolveDiffuseHit(hit, receiver, ray.direction, full_size);
            }
            return miss;
        }
        previous_distance = distance;
    }
    return miss;
}

[numthreads(64, 1, 1)]
void computeShader(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gTrace.ray_count)
    {
        return;
    }
    uint2 full_size;
    gDepth.GetDimensions(full_size.x, full_size.y);
    const uint pixel_index = (gTrace.first_ray + id.x) % (gTrace.width * gTrace.height);
    const uint2 trace_pixel = uint2(pixel_index % gTrace.width, pixel_index / gTrace.width);
    const uint2 receiver = getTraceReceiverPixel(trace_pixel, uint2(gTrace.width, gTrace.height), full_size);
    const ScreenSpaceTraceView view = { gTrace.view_projection, float2(full_size), gTrace.near_plane, gTrace.far_plane };
    RayTracingRay ray = gRays[id.x];
    const SoftwareGiScreenHit hit = traceScreenRay(ray, receiver, view, full_size);
    gScreenHits[id.x] = hit;
    if (hit.pixel != kRayTracingMiss)
    {
        // The screen hit supplies surface radiance and occludes the sky.
        // Preserve direction and origin while preventing Radeon Rays and secondary traversal.
        ray.max_t = 0.0;
        gRays[id.x] = ray;
    }
}
