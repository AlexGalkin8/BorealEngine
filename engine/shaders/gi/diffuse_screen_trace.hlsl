#include "gi/software_gi_common.hlsli"
#include "normal_encoding.hlsli"
#include "screen_space_trace.hlsli"
#include "fidelityfx_sssr_trace.hlsli"

Texture2D<float> gDepth : register(t0);
Texture2D<float2> gGeometricNormal : register(t1);
Texture2D<float> gDepthPyramid : register(t2);
RWStructuredBuffer<SoftwareGiRay> gRays : register(u0);
RWStructuredBuffer<SoftwareGiScreenHit> gScreenHits : register(u1);

cbuffer DiffuseScreenTraceConstants : register(b0)
{
    float4x4 gViewProjection;
    uint2 gTraceSize;
    uint gRayCount;
    uint gFirstRay;
    float gNear;
    float gFar;
    float gMaxDistance;
    uint gPyramidMips;
}

// Use the same depth crossing and refinement criteria as the standalone SSGI pass.
static const float kStepLength = 0.1;
static const float kHitThickness = 0.03;
static const uint kRefinementSteps = 5;
static const float kMinEdgeDistance = 0.02;

SoftwareGiScreenHit traceScreenRay(SoftwareGiRay ray, uint2 receiver, ScreenSpaceTraceView view, uint2 full_size)
{
    SoftwareGiScreenHit miss = { kSoftwareGiMiss, 0.0 };
    if (ray.max_t <= 0.0)
    {
        return miss;
    }
    ScreenSpaceProbe origin;
    if (!sampleScreenSpaceDepth(gDepth, view, ray.origin, origin) || !origin.has_surface || origin.depth_delta >= 0.0)
    {
        return miss;
    }
    const float max_distance = min(gMaxDistance, ray.max_t);
    if (gPyramidMips != 0)
    {
        ScreenSpaceHit hit;
        if (traceFidelityFxSssr(gDepthPyramid, view, gPyramidMips, ray.origin, ray.direction, max_distance, hit))
        {
            const uint2 pixel = min(uint2(hit.uv * view.dimensions), full_size - 1u);
            const float2 edge = min(hit.uv, 1.0 - hit.uv);
            const float3 normal = decodeOctahedralNormal(gGeometricNormal.Load(int3(pixel, 0)));
            if (any(pixel != receiver) && dot(normal, ray.direction) < 0.0 &&
                min(edge.x, edge.y) >= kMinEdgeDistance && hit.depth_delta <= kHitThickness * 0.5)
            {
                SoftwareGiScreenHit result = { pixel.y * full_size.x + pixel.x, hit.distance };
                return result;
            }
        }
        return miss;
    }
    const uint steps = uint(ceil(max_distance / kStepLength));
    float previous_distance = 0.0;
    for (uint step = 1; step <= steps; ++step)
    {
        const float distance = min(float(step) * kStepLength, max_distance);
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
                previous_distance, distance, probe, kRefinementSteps, kHitThickness, hit))
            {
                const uint2 pixel = min(uint2(hit.uv * view.dimensions), full_size - 1u);
                const float2 edge = min(hit.uv, 1.0 - hit.uv);
                const float3 normal = decodeOctahedralNormal(gGeometricNormal.Load(int3(pixel, 0)));
                // Reject self intersections, backfaces and unreliable viewport-edge hits.
                if (any(pixel != receiver) && dot(normal, ray.direction) < 0.0 &&
                    min(edge.x, edge.y) >= kMinEdgeDistance && hit.depth_delta <= kHitThickness * 0.5)
                {
                    SoftwareGiScreenHit result = { pixel.y * full_size.x + pixel.x, hit.distance };
                    return result;
                }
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
    if (id.x >= gRayCount)
    {
        return;
    }
    uint2 full_size;
    gDepth.GetDimensions(full_size.x, full_size.y);
    const uint pixel_index = (gFirstRay + id.x) % (gTraceSize.x * gTraceSize.y);
    const uint2 trace_pixel = uint2(pixel_index % gTraceSize.x, pixel_index / gTraceSize.x);
    const uint2 receiver = getTraceReceiverPixel(trace_pixel, gTraceSize, full_size);
    const ScreenSpaceTraceView view = { gViewProjection, float2(full_size), gNear, gFar };
    SoftwareGiRay ray = gRays[id.x];
    const SoftwareGiScreenHit hit = traceScreenRay(ray, receiver, view, full_size);
    gScreenHits[id.x] = hit;
    if (hit.pixel != kSoftwareGiMiss)
    {
        // The screen hit supplies surface radiance and occludes the sky.
        // Preserve direction and origin while preventing Radeon Rays and secondary traversal.
        ray.max_t = 0.0;
        gRays[id.x] = ray;
    }
}
