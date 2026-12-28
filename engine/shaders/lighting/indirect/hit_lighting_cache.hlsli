#ifndef BOREAL_HIT_LIGHTING_CACHE_HLSLI
#define BOREAL_HIT_LIGHTING_CACHE_HLSLI

#include "lighting/indirect/raytraced_gi.hlsli"
#include "shared/gi_lighting.hlsli"

struct HitLightingCacheEntry
{
    uint4 key;
    // RGB stores incident diffuse light before applying the hit material.
    // W = 1 + visibility + 4 * cosine sample code (code zero for Lambert). Zero W is a cache miss.
    float4 indirect_and_visibility;
};

// Owners are one-based primary ray indices. Paths without continuation sharing use just the first slot.
static const uint kSingleSlotOwner = 0xffffffffu;
static const uint kHitLightingCacheProbes = 4;
static const float kHitLightingCacheCellSize = 0.1;
static const float kHitLightingCacheCellDiagonal = kHitLightingCacheCellSize * 1.7320508;

uint4 getHitLightingCacheKey(RayTracingHit hit, float3 position)
{
    // Restrict reuse to the same triangle and a 10 cm world-space cell.
    return uint4(asuint(int3(floor(position / kHitLightingCacheCellSize))), hit.primitive_index);
}

#if defined(SOFTWARE_GI_BOUNCE_RAYS) || (defined(SOFTWARE_GI_ACCUMULATED_BOUNCES) && !defined(SOFTWARE_GI_SPECULAR))
// Only read immutable primary hits here. A successful atomic claim does not publish other writes
// from the winning thread in the same dispatch. A hash collision must keep its own continuation.
bool canShareDiffusePath(uint owner, uint4 key, RayTracingHit hit, float3 geometric_normal)
{
    if (owner == 0) return false;
    const RayTracingHit other = gHits[owner - 1u];
    if (other.instance != hit.instance || other.primitive_index != hit.primitive_index) return false;
    float3 position, unused;
    getRayHitSurface(gVertices, other, position, unused);
    if (any(getHitLightingCacheKey(other, position) != key)) return false;
    const float3 a = getRayHitShadingNormal(gTriangles, gMaterials, gSurfaceVertices, hit, geometric_normal);
    const float3 b = getRayHitShadingNormal(gTriangles, gMaterials, gSurfaceVertices, other, geometric_normal);
    return dot(a, b) >= 0.99;
}
#endif

bool canReuseHitLighting(float material_roughness, float hit_distance)
{
    // GGX alpha estimates the angular footprint of the reflected lobe. The cell diagonal bounds
    // the displacement between any cached sample and the actual hit. Preserve fine shadow edges
    // when the lobe footprint is smaller than that displacement.
    const float footprint = getReflectionFootprint(material_roughness, hit_distance);
    return footprint >= kHitLightingCacheCellDiagonal;
}

bool canCachePointVisibility(float3 position, SoftwareGiLights lights, bool traced)
{
    if (lights.point_shadows == 0 || traced) return true;
    // A nearby hit in this cell could require a shadow ray even though this one did not.
    const float3 to_light = lights.point_position - position;
    const float radius = lights.point_radius + kHitLightingCacheCellDiagonal;
    return dot(to_light, to_light) >= radius * radius;
}

uint getHitLightingCacheIndex(uint4 key, uint mask)
{
    uint hash = key.x * 73856093u ^ key.y * 19349663u ^ key.z * 83492791u ^ key.w * 2654435761u;
    hash ^= hash >> 16;
    hash *= 0x7feb352du;
    return (hash ^ (hash >> 15)) & mask;
}

#endif
