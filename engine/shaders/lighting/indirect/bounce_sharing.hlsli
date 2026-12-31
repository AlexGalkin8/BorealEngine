#ifndef BOREAL_BOUNCE_SHARING_HLSLI
#define BOREAL_BOUNCE_SHARING_HLSLI

#ifndef SOFTWARE_GI_CONTINUE_BRDF
// Return a one-based ray index. Zero means a hash collision and a private continuation.
uint claimDiffuseSample(uint index, RayTracingHit hit, float3 position, float3 geometric_normal, uint hash, uint mask, out uint probe)
{
    probe = 0;
    const uint4 key = getHitLightingCacheKey(hit, position);
    [loop]
    for (uint i = 0; i < kHitLightingCacheProbes; ++i)
    {
        uint owner;
        InterlockedCompareExchange(gHitCacheOwners[(hash + i) & mask], 0u, index + 1u, owner);
        if (owner == 0)
        {
            probe = i + 1u;
            return index + 1u;
        }
        if (canShareDiffusePath(owner, key, hit, geometric_normal)) return owner;
    }
    return 0;
}
#endif

// Rotate the cosine proposal per world cell independently of which thread won the slot.
float2 cellSample(uint3 cell, uint primitive, uint sample_index)
{
    // Compact primitive indices can differ between world and local BLAS builds.
    // Use the source triangle to rotate the sample. Cache ownership still tests the exact hit.
    const uint3 v = gTriangles[primitive].vertices;
    const uint triangle_hash = v.x * 1597334677u ^ v.y * 3812015801u ^ v.z * 2798796415u;
    uint hash = cell.x * 73856093u ^ cell.y * 19349663u ^ cell.z * 83492791u ^ triangle_hash;
    hash = (hash ^ (hash >> 16)) * 0x7feb352du;
    hash ^= hash >> 15;
    const uint2 phase = uint2(hash, hash * 0x9e3779b9u) + sample_index * uint2(0x6a09e669u, 0xbb67ae87u);
    return (float2(phase >> 16) + 0.5) / 65536.0;
}

#if defined(SOFTWARE_GI_BRDF_CACHE) && !defined(SOFTWARE_GI_CONTINUE_BRDF)
uint encodeCosineSample(float2 xi)
{
    const uint2 bits = min(uint2(saturate(xi) * 1024.0), 1023u);
    return 1u + (bits.x | (bits.y << 10));
}
#elif defined(SOFTWARE_GI_CONTINUE_BRDF)
// Only cosine proposals enter this table. The immutable input hit identifies the owner even within one dispatch.
uint claimSkySample(uint index, RayTracingHit hit, SkyCacheKey key, uint hash, uint first, uint count)
{
    uint capacity;
    gHitCacheOwners.GetDimensions(capacity);
    uint owner;
    InterlockedCompareExchange(gHitCacheOwners[hash & (capacity - 1u)], 0u, index + 1u, owner);
    if (owner == 0 || (owner - 1u - first) >= count) return index;
    const RayTracingHit other = gHits[owner - 1u];
    if (other.instance != hit.instance || other.primitive_index != hit.primitive_index) return index;
    float3 position, unused;
    getRayHitSurface(gVertices, other, position, unused);
    const SkyCacheKey stored = makeSkyCacheKey(position, other.primitive_index, owner - 1u);
    return all(stored.cell == key.cell) ? owner - 1u : index;
}
#endif

#endif // BOREAL_BOUNCE_SHARING_HLSLI
