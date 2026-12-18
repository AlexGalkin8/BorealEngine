#include "gi/software_gi_common.hlsli"

cbuffer RayCompactionConstants : register(b0)
{
    uint gRayCount;
    uint gClosestHit;
    uint gCacheBatch;
    uint gCacheMask;
}

#if defined(RAY_CACHE_CLAIM) || defined(RAY_REUSE_VISIBILITY)
struct RayCacheKey
{
    SoftwareGiRay ray;
    uint representative;
};

static const uint kCachedSlot = 0x80000000;
static const uint kDuplicateRay = 0x40000000;

uint getCacheSlot(SoftwareGiRay ray)
{
    const uint4 a = asuint(float4(ray.origin, ray.min_t));
    const uint4 b = asuint(float4(ray.direction, ray.max_t));
    uint hash = a.x * 1597334677u ^ a.y * 3812015801u ^ a.z * 2798796415u ^ a.w * 277803737u;
    hash ^= b.x * 747796405u ^ b.y * 2891336453u ^ b.z * 2246822519u ^ b.w * 3266489917u;
    hash = (hash ^ (hash >> 16)) * 2246822519u;
    return (hash ^ (hash >> 13)) & gCacheMask;
}

bool sameRay(SoftwareGiRay a, SoftwareGiRay b)
{
    return all(asuint(float4(a.origin, a.min_t)) == asuint(float4(b.origin, b.min_t))) &&
        all(asuint(float4(a.direction, a.max_t)) == asuint(float4(b.direction, b.max_t)));
}
#endif

#ifdef RAY_CACHE_CLAIM
StructuredBuffer<SoftwareGiRay> gRays : register(t0);
RWStructuredBuffer<uint> gCacheOwners : register(u0);
RWStructuredBuffer<RayCacheKey> gCacheKeys : register(u1);

[numthreads(128, 1, 1)]
void computeShader(uint3 id : SV_DispatchThreadID)
{
    const uint index = id.x;
    if (gRayCount == 0)
    {
        if (index <= gCacheMask)
        {
            gCacheOwners[index] = 0;
        }
        return;
    }
    if (index >= gRayCount)
    {
        return;
    }
    const SoftwareGiRay ray = gRays[index];
    if (!(ray.max_t > 0.0))
    {
        return;
    }
    const uint slot = getCacheSlot(ray);
    uint previous;
    InterlockedCompareExchange(gCacheOwners[slot], 0, gCacheBatch, previous);
    if (previous == 0)
    {
        const RayCacheKey key = { ray, index };
        gCacheKeys[slot] = key;
    }
}
#elif defined(RAY_COMPACT_SCATTER)
StructuredBuffer<uint> gCompactIndices : register(t0);
ByteAddressBuffer gCompactHits : register(t1);
RWByteAddressBuffer gHits : register(u0);
#ifdef RAY_REUSE_VISIBILITY
StructuredBuffer<SoftwareGiRay> gRays : register(t2);
StructuredBuffer<uint> gCacheOwners : register(t3);
StructuredBuffer<RayCacheKey> gCacheKeys : register(t4);
RWStructuredBuffer<uint> gCacheVisibility : register(u1);
#endif

[numthreads(128, 1, 1)]
void computeShader(uint3 id : SV_DispatchThreadID)
{
    const uint index = id.x;
    if (index >= gRayCount)
    {
        return;
    }
    uint compact_index = gCompactIndices[index];
    if (compact_index == kSoftwareGiMiss)
    {
        if (gClosestHit != 0)
        {
            gHits.Store4(index * 16, uint4(0, 0, kSoftwareGiMiss, kSoftwareGiMiss));
        }
        else
        {
            gHits.Store(index * 4, kSoftwareGiMiss);
        }
        return;
    }
#ifdef RAY_REUSE_VISIBILITY
    if ((compact_index & kCachedSlot) != 0)
    {
        gHits.Store(index * 4, gCacheVisibility[compact_index & ~kCachedSlot]);
        return;
    }
    if ((compact_index & kDuplicateRay) != 0)
    {
        const uint representative = compact_index & ~kDuplicateRay;
        gHits.Store(index * 4, gCompactHits.Load(gCompactIndices[representative] * 4));
        return;
    }
    const uint hit = gCompactHits.Load(compact_index * 4);
    gHits.Store(index * 4, hit);
    const uint slot = getCacheSlot(gRays[index]);
    if (gCacheOwners[slot] == gCacheBatch && gCacheKeys[slot].representative == index)
    {
        gCacheVisibility[slot] = hit;
    }
#else
    if (gClosestHit != 0)
    {
        gHits.Store4(index * 16, gCompactHits.Load4(compact_index * 16));
    }
    else
    {
        gHits.Store(index * 4, gCompactHits.Load(compact_index * 4));
    }
#endif
}
#else
StructuredBuffer<SoftwareGiRay> gRays : register(t0);
RWStructuredBuffer<SoftwareGiRay> gCompactRays : register(u0);
RWStructuredBuffer<uint> gCompactIndices : register(u1);
RWStructuredBuffer<uint> gActiveCount : register(u2);
#ifdef RAY_REUSE_VISIBILITY
StructuredBuffer<uint> gCacheOwners : register(t1);
StructuredBuffer<RayCacheKey> gCacheKeys : register(t2);
#endif

[numthreads(128, 1, 1)]
void computeShader(uint3 id : SV_DispatchThreadID)
{
    const uint index = id.x;
    if (gRayCount == 0)
    {
        if (index == 0)
        {
            gActiveCount[0] = 0;
        }
        return;
    }
    if (index >= gRayCount)
    {
        return;
    }
    const SoftwareGiRay ray = gRays[index];
    bool active = ray.max_t > 0.0;
    uint reused_index = kSoftwareGiMiss;
#ifdef RAY_REUSE_VISIBILITY
    if (active)
    {
        const uint slot = getCacheSlot(ray);
        const uint owner = gCacheOwners[slot];
        if (owner != 0)
        {
            const RayCacheKey key = gCacheKeys[slot];
            if (sameRay(ray, key.ray))
            {
                if (owner != gCacheBatch)
                {
                    reused_index = kCachedSlot | slot;
                    active = false;
                }
                else if (key.representative != index)
                {
                    reused_index = kDuplicateRay | key.representative;
                    active = false;
                }
            }
        }
    }
#endif
    const uint wave_count = WaveActiveCountBits(active);
    const uint local_index = WavePrefixCountBits(active);
    uint wave_offset = 0;
    if (WaveIsFirstLane() && wave_count != 0)
    {
        InterlockedAdd(gActiveCount[0], wave_count, wave_offset);
    }
    wave_offset = WaveReadLaneFirst(wave_offset);
    const uint compact_index = active ? wave_offset + local_index : reused_index;
    gCompactIndices[index] = compact_index;
    if (active)
    {
        gCompactRays[compact_index] = ray;
    }
}
#endif
