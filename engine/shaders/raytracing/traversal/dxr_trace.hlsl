#include "raytracing/ray_hit_remap.hlsli"

RaytracingAccelerationStructure gScene : register(t0);
RWStructuredBuffer<RayTracingRay> gRays : register(u0);

#ifdef RAY_TRACE_ANY
RWStructuredBuffer<uint> gHits : register(u1);
static const uint kQueryFlags = RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH;
#else
StructuredBuffer<RayTracingInstanceHitRemap> gInstanceRemap : register(t1);
StructuredBuffer<uint> gPrimitiveRemap : register(t2);
RWStructuredBuffer<RayTracingHit> gHits : register(u1);
static const uint kQueryFlags = RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES;
#endif

cbuffer DxrTraceConstants : register(b0)
{
    uint gRayCount;
    uint gFirstRay;
    uint gInstanceCount;
    uint gPrimitiveRemapCount;
}

[numthreads(64, 1, 1)]
void computeShader(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gRayCount) return;

    const uint index = gFirstRay + id.x;
    const RayTracingRay ray = gRays[index];
#ifdef RAY_TRACE_ANY
    uint hit = kRayTracingMiss;
#else
    RayTracingHit hit = (RayTracingHit)0;
    hit.instance = kRayTracingMiss;
#endif

    // Inactive slots may contain stale origins and directions. Keep t in the caller's parametric space.
    if (ray.max_t > 0.0 && ray.min_t >= 0.0 && ray.min_t <= ray.max_t)
    {
        RayDesc desc;
        desc.Origin = ray.origin;
        desc.Direction = ray.direction;
        desc.TMin = ray.min_t;
        desc.TMax = ray.max_t;
        RayQuery<kQueryFlags> query;
        query.TraceRayInline(gScene, RAY_FLAG_NONE, 0xff, desc);
        // Only opaque triangles participate. No candidate requires a shader decision.
        query.Proceed();
        if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
        {
#ifdef RAY_TRACE_ANY
            hit = query.CommittedInstanceIndex();
#else
            hit.instance = query.CommittedInstanceIndex();
            hit.primitive_index = query.CommittedPrimitiveIndex();
            hit.uv = query.CommittedTriangleBarycentrics();
            hit = remapSceneHit(hit, gInstanceRemap, gPrimitiveRemap, gInstanceCount, gPrimitiveRemapCount);
#endif
        }
    }
    gHits[index] = hit;
}
