#ifndef BOREAL_HIT_LIGHTING_CACHE_HLSLI
#define BOREAL_HIT_LIGHTING_CACHE_HLSLI

#include "lighting/indirect/raytraced_gi.hlsli"

struct HitLightingCacheEntry
{
    uint4 key;
    float4 incoming_lighting;
};

static const float kHitLightingCacheCellSize = 0.1;
static const float kHitLightingCacheCellDiagonal = kHitLightingCacheCellSize * 1.7320508;

uint4 getHitLightingCacheKey(RayTracingHit hit, float3 position)
{
    // Restrict reuse to the same triangle and a 10 cm world-space cell.
    return uint4(asuint(int3(floor(position / kHitLightingCacheCellSize))), hit.primitive_index);
}

bool canReuseHitLighting(float material_roughness, float hit_distance)
{
    // GGX alpha estimates the angular footprint of the reflected lobe. The cell diagonal bounds
    // the displacement between any cached sample and the actual hit. Preserve fine shadow edges
    // when the lobe footprint is smaller than that displacement.
    const float footprint = getReflectionFootprint(material_roughness, hit_distance);
    return footprint >= kHitLightingCacheCellDiagonal;
}

uint getHitLightingCacheIndex(uint4 key, uint mask)
{
    uint hash = key.x * 73856093u ^ key.y * 19349663u ^ key.z * 83492791u ^ key.w * 2654435761u;
    hash ^= hash >> 16;
    hash *= 0x7feb352du;
    return (hash ^ (hash >> 15)) & mask;
}

#endif
