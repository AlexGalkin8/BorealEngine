#include "lighting/diffuse/diffuse_sky_sampling.hlsli"
#include "common/hemisphere_sampling.hlsli"

#include "lighting/diffuse/sky_bounce_cache.hlsli"

#if defined(SOFTWARE_GI_GENERATE_SKY_RAYS) || defined(SOFTWARE_GI_CLAIM_SKY_CACHE)
StructuredBuffer<RayTracingRay> gPrimaryRays : register(t0);
StructuredBuffer<RayTracingHit> gPrimaryHits : register(t1);
StructuredBuffer<float3> gVertices : register(t2);
#ifdef SOFTWARE_GI_CLAIM_SKY_CACHE
StructuredBuffer<float4> gSpecularWeights : register(t3);
RWBuffer<uint> gCacheOwners : register(u0);
RWStructuredBuffer<SkyCacheKey> gCacheKeys : register(u1);
RWStructuredBuffer<float4> gCacheLighting : register(u2);
#else
RWStructuredBuffer<RayTracingRay> gSkyRays : register(u0);
StructuredBuffer<RaySurfaceTriangle> gTriangles : register(t3);
StructuredBuffer<RaySurfaceMaterial> gMaterials : register(t4);
StructuredBuffer<RaySurfaceVertex> gSurfaceVertices : register(t5);
#ifdef SOFTWARE_GI_SKY_CACHE
Buffer<uint> gCacheOwners : register(t6);
StructuredBuffer<SkyCacheKey> gCacheKeys : register(t7);
StructuredBuffer<float4> gCacheLighting : register(t8);
StructuredBuffer<float4> gSpecularWeights : register(t9);
#endif
#endif
#else
StructuredBuffer<RayTracingRay> gSkyRays : register(t0);
StructuredBuffer<uint> gSkyHits : register(t1);
Texture2D<float4> gEnvironment : register(t2);
#ifdef SOFTWARE_GI_TERMINAL_SKY
RWStructuredBuffer<SoftwareGiBouncePath> gBouncePaths : register(u0);
#else
RWStructuredBuffer<float4> gSkyIrradiance : register(u0);
#endif
#ifdef SOFTWARE_GI_SKY_CACHE
StructuredBuffer<RayTracingRay> gPrimaryRays : register(t3);
StructuredBuffer<RayTracingHit> gPrimaryHits : register(t4);
StructuredBuffer<float3> gVertices : register(t5);
Buffer<uint> gCacheOwners : register(t6);
StructuredBuffer<SkyCacheKey> gCacheKeys : register(t7);
StructuredBuffer<float4> gSpecularWeights : register(t8);
RWStructuredBuffer<float4> gCacheLighting : register(u1);
#endif
#endif

cbuffer SoftwareGiSky : register(b0)
{
    uint gPixelCount;
    uint gFirstHit;
    uint gHitCount;
    uint gPrimarySampleOffset;
    uint gSkySampleCount;
    float gTraceDistance;
    uint gBounceIndex;
    uint gCacheBatch;
    uint gCacheMask;
    uint gTerminalSky;
    uint gSpecular;
    float gSkyIntensity;
}

#if defined(SOFTWARE_GI_GENERATE_SKY_RAYS) || defined(SOFTWARE_GI_CLAIM_SKY_CACHE) || defined(SOFTWARE_GI_SKY_CACHE)
bool getSkyBounceSurface(uint hit_index, out RayTracingHit hit, out float3 position, out float3 normal)
{
    const RayTracingRay primary = gPrimaryRays[hit_index];
    hit = gPrimaryHits[hit_index];
    return getFrontFacingHitSurface(gVertices, primary, hit, position, normal);
}
#endif

#ifdef SOFTWARE_GI_SKY_CACHE
bool canReuseSkyCacheAtHit(uint hit_index, float3 position)
{
    if (gSpecular == 0)
    {
        return true;
    }
    const RayTracingRay ray = gPrimaryRays[hit_index];
    const float distance = max(dot(position - ray.origin, ray.direction), 0.0);
    return canReuseSkyCache(gSpecularWeights[hit_index].w, distance);
}

#ifndef SOFTWARE_GI_CLAIM_SKY_CACHE
uint findSkyCacheOwner(SkyCacheKey key, uint slot, out uint representative)
{
    representative = key.representative;
    const uint batch = gCacheOwners[slot];
    if (batch == 0)
    {
        return 0;
    }
    const SkyCacheKey stored = gCacheKeys[slot];
    if (stored.primitive != key.primitive || any(stored.cell != key.cell))
    {
        return 0;
    }
    representative = stored.representative;
    return batch;
}
#endif
#endif

#if !defined(SOFTWARE_GI_GENERATE_SKY_RAYS) && !defined(SOFTWARE_GI_CLAIM_SKY_CACHE)
void writeSkyLighting(uint hit_index, float3 radiance)
{
#ifdef SOFTWARE_GI_TERMINAL_SKY
    // Preserve all lighting accumulated at earlier diffuse bounces.
    SoftwareGiBouncePath path = { float3(1.0, 1.0, 1.0), float3(0.0, 0.0, 0.0) };
    if (gBounceIndex > 1)
    {
        path = gBouncePaths[hit_index];
    }
    path.radiance += path.throughput * gSkyIntensity * radiance;
    gBouncePaths[hit_index] = path;
#else
    gSkyIrradiance[hit_index] = float4(radiance, 0.0);
#endif
}
#endif

[numthreads(64, 1, 1)]
void computeShader(uint3 id : SV_DispatchThreadID)
{
    const uint index = id.x;
    if (index >= gHitCount)
    {
        return;
    }

    const uint hit_index = gFirstHit + index;
#if defined(SOFTWARE_GI_CLAIM_SKY_CACHE)
    RayTracingHit hit;
    float3 position, normal;
    if (getSkyBounceSurface(hit_index, hit, position, normal) && canReuseSkyCacheAtHit(hit_index, position))
    {
        const SkyCacheKey key = makeSkyCacheKey(position, hit.primitive_index, hit_index);
        const uint slot = getSkyCacheSlot(key, gCacheMask);
        uint previous_batch;
        InterlockedCompareExchange(gCacheOwners[slot], 0, gCacheBatch, previous_batch);
        if (previous_batch == 0)
        {
            gCacheKeys[slot] = key;
            gCacheLighting[slot] = 0.0;
        }
    }
#elif defined(SOFTWARE_GI_GENERATE_SKY_RAYS)
    RayTracingRay sky = { float3(0.0, 0.0, 0.0), 0.0, float3(0.0, 1.0, 0.0), 0.0 };
    RayTracingHit hit;
    float3 position, normal;
    float3 shading_normal = 0.0;
    bool trace = getSkyBounceSurface(hit_index, hit, position, normal);
#ifdef SOFTWARE_GI_SKY_CACHE
    if (trace && canReuseSkyCacheAtHit(hit_index, position))
    {
        const SkyCacheKey key = makeSkyCacheKey(position, hit.primitive_index, hit_index);
        const uint slot = getSkyCacheSlot(key, gCacheMask);
        uint representative;
        const uint batch = findSkyCacheOwner(key, slot, representative);
        if (batch == gCacheBatch)
        {
            trace = representative == hit_index;
        }
        else if (batch != 0)
        {
            trace = gCacheLighting[slot].w == 0.0;
        }
    }
#endif
    if (trace)
    {
        shading_normal = getRayHitShadingNormal(gTriangles, gMaterials, gSurfaceVertices, hit, normal);
    }

    const uint pixel = hit_index % gPixelCount;
    const uint primary_sample = gPrimarySampleOffset + hit_index / gPixelCount;
    const uint hash_seed = gTerminalSky != 0
        ? (pixel * 747796405u) ^ (primary_sample * 2891336453u + gBounceIndex * 277803737u)
        : (pixel * 1597334677u) ^ (primary_sample * 3812015801u) ^ (gBounceIndex * 277803737u);
    const float trace_distance = gTerminalSky != 0 ? gPrimaryRays[hit_index].max_t : gTraceDistance;
    for (uint sample_index = 0; sample_index < gSkySampleCount; ++sample_index)
    {
        if (trace)
        {
            // Keep the original sample sequence across windows and bounces.
            uint hash = hash_seed ^ (sample_index * 2798796415u);
            hash = (hash ^ (hash >> 16)) * 2246822519u;
            hash ^= hash >> 13;
            const float2 random = (float2(hash & 65535u, hash >> 16) + 0.5) / 65536.0;
            const float radius_squared = (float(sample_index) + random.x) / float(gSkySampleCount);
            sky = generateDiffuseRay(position + normal * kRayOriginBias, shading_normal, normal,
                float2(radius_squared, random.y), kRayOriginBias, trace_distance);
        }
        gSkyRays[sample_index * gHitCount + index] = sky;
    }
#else
    uint traced_index = index;
    bool publish = false;
    uint slot = 0;
#ifdef SOFTWARE_GI_SKY_CACHE
    RayTracingHit hit;
    float3 position, normal;
    if (getSkyBounceSurface(hit_index, hit, position, normal) && canReuseSkyCacheAtHit(hit_index, position))
    {
        const SkyCacheKey key = makeSkyCacheKey(position, hit.primitive_index, hit_index);
        slot = getSkyCacheSlot(key, gCacheMask);
        uint representative;
        const uint batch = findSkyCacheOwner(key, slot, representative);
        if (batch == gCacheBatch)
        {
            // All matching hits can read the representative's traced rays after traversal.
            traced_index = representative - gFirstHit;
            publish = representative == hit_index;
        }
        else if (batch != 0)
        {
            const float4 cached = gCacheLighting[slot];
            if (cached.w != 0.0)
            {
                writeSkyLighting(hit_index, cached.rgb);
                return;
            }
        }
    }
#endif
    float3 accumulated = 0.0;
    for (uint sample_index = 0; sample_index < gSkySampleCount; ++sample_index)
    {
        const uint ray_index = sample_index * gHitCount + traced_index;
        accumulated += sampleUnoccludedSky(gEnvironment, gSkyRays[ray_index], gSkyHits[ray_index]) / float(gSkySampleCount);
    }
    writeSkyLighting(hit_index, accumulated);
#ifdef SOFTWARE_GI_SKY_CACHE
    if (publish)
    {
        gCacheLighting[slot] = float4(accumulated, 1.0);
    }
#endif
#endif
}
