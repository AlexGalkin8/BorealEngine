#include "gi/software_gi_common.hlsli"
#include "gi/hit_lighting_cache.hlsli"

StructuredBuffer<SoftwareGiHit> gHits : register(t0);
StructuredBuffer<float3> gVertices : register(t1);
Buffer<uint> gOwners : register(t2);
StructuredBuffer<HitLightingCacheEntry> gEntries : register(t3);
StructuredBuffer<float4> gSpecularWeights : register(t4);
RWStructuredBuffer<SoftwareGiRay> gRays : register(u0);
RWStructuredBuffer<float4> gResults : register(u1);

cbuffer HitLightingConstants : register(b0)
{
    uint gRayCount;
    uint gCacheMask;
}

[numthreads(64, 1, 1)]
void computeShader(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gRayCount) return;
    gResults[id.x] = 0.0;
    SoftwareGiRay ray = gRays[id.x];
    const SoftwareGiHit hit = gHits[id.x];
    if (ray.max_t <= 0.0 || hit.instance == kSoftwareGiMiss) return;
    float3 position, normal;
    getSoftwareGiHitSurface(gVertices, hit, position, normal);
    if (dot(normal, ray.direction) >= 0.0) return;
    const float distance = max(dot(position - ray.origin, ray.direction), 1e-4);
    if (!canReuseHitLighting(gSpecularWeights[id.x].w, distance)) return;
    const uint4 key = getHitLightingCacheKey(hit, position);
    const uint slot = getHitLightingCacheIndex(key, gCacheMask);
    if (gOwners[slot] == 0) return;
    const HitLightingCacheEntry entry = gEntries[slot];
    if (any(entry.key != key)) return;
    gResults[id.x] = float4(entry.incoming_lighting.rgb, distance);
    // Preserve the closest-hit record and suppress the secondary visibility rays.
    ray.max_t = 0.0;
    gRays[id.x] = ray;
}
