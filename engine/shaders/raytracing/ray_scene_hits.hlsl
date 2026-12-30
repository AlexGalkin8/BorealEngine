#include "raytracing/ray_hit_remap.hlsli"

StructuredBuffer<RayTracingInstanceHitRemap> gInstanceRemap : register(t0);
StructuredBuffer<uint> gPrimitiveRemap : register(t1);
RWStructuredBuffer<RayTracingHit> gHits : register(u0);

cbuffer RaySceneConstants : register(b0)
{
    uint gRayCount;
    uint gInstanceCount;
    uint gPrimitiveRemapCount;
}

[numthreads(64, 1, 1)]
void computeShader(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gRayCount) return;
    const RayTracingHit hit = gHits[id.x];
    if (hit.instance == kRayTracingMiss) return;
    gHits[id.x] = remapSceneHit(hit, gInstanceRemap, gPrimitiveRemap, gInstanceCount, gPrimitiveRemapCount);
}
