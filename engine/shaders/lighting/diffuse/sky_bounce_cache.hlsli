#ifndef BOREAL_SKY_BOUNCE_CACHE_HLSLI
#define BOREAL_SKY_BOUNCE_CACHE_HLSLI

#include "lighting/indirect/raytraced_gi.hlsli"

struct SkyCacheKey
{
    int3 cell;
    uint primitive;
    uint representative;
};

static const float kSkyCacheCellSize = 0.125;

bool canReuseSkyCache(float roughness, float distance)
{
    // Match the cache's spatial resolution to the reflected GGX lobe.
    return getReflectionFootprint(roughness, distance) >= kSkyCacheCellSize * 1.7320508;
}

SkyCacheKey makeSkyCacheKey(float3 position, uint primitive, uint hit_index)
{
    // Match the world-space cell and primitive to keep opposite sides of a wall separate.
    const SkyCacheKey key = { int3(floor(position / kSkyCacheCellSize)), primitive, hit_index };
    return key;
}

uint getSkyCacheSlot(SkyCacheKey key, uint mask)
{
    const uint3 cell = asuint(key.cell);
    uint hash = (cell.x * 1597334677u) ^ (cell.y * 3812015801u) ^ (cell.z * 2798796415u) ^ (key.primitive * 277803737u);
    hash = (hash ^ (hash >> 16)) * 2246822519u;
    return (hash ^ (hash >> 13)) & mask;
}

#endif // BOREAL_SKY_BOUNCE_CACHE_HLSLI
