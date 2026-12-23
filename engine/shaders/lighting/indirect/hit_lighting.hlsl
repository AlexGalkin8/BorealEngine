#if defined(SOFTWARE_GI_PIXEL_RADIANCE) == defined(SOFTWARE_GI_BOUNCE_RADIANCE)
#error Hit lighting requires exactly one primary or bounce radiance variant.
#endif

#include "lighting/indirect/raytraced_gi.hlsli"
#include "common/shader_constants.hlsli"
#include "lighting/denoising/reblur_distance.hlsli"
#include "lighting/direct/point_light_data.hlsli"

StructuredBuffer<RayTracingRay> gRays : register(t0);
StructuredBuffer<RayTracingHit> gHits : register(t1);
StructuredBuffer<float3> gVertices : register(t2);

StructuredBuffer<RaySurfaceTriangle> gTriangles : register(t3);
StructuredBuffer<uint> gPointOccluded : register(t4);
StructuredBuffer<uint> gSunOccluded : register(t5);

#include "raytracing/ray_material.hlsli"

#if defined(SOFTWARE_GI_SPECULAR) || defined(SOFTWARE_GI_BOUNCE_RADIANCE)
#include "lighting/environment_sampling.hlsli"
#endif

#ifdef SOFTWARE_GI_ACCUMULATED_BOUNCES
StructuredBuffer<SoftwareGiBouncePath> gBouncePaths : register(t0, space1);
#endif

StructuredBuffer<float4> gSkyIrradiance : register(t0, space2);

#ifdef SOFTWARE_GI_PIXEL_RADIANCE
#ifdef SOFTWARE_GI_HIT_LIGHTING_CACHE
#include "lighting/indirect/hit_lighting_cache.hlsli"
#ifdef SOFTWARE_GI_SPECULAR
StructuredBuffer<float4> gCachedHitLighting : register(t0, space3);
#else
RWBuffer<uint> gHitCacheOwners : register(u0, space3);
RWStructuredBuffer<HitLightingCacheEntry> gHitCacheEntries : register(u1, space3);
#endif
#endif
#ifdef SOFTWARE_GI_SPECULAR
#include "common/space_transform.hlsli"
Texture2D<float4> gSpecularEnvironment : register(t1, space2);
StructuredBuffer<float4> gSpecularWeights : register(t2, space2);
Texture2D<float4> gSsrHits : register(t3, space2);
Texture2D<float4> gSsrSourceLighting : register(t4, space2);
Texture2D<float4> gSpecularResponse : register(t5, space2);
#else
StructuredBuffer<SoftwareGiScreenHit> gScreenHits : register(t1, space2);
Texture2D<float4> gScreenSourceLighting : register(t2, space2);
#endif
RWStructuredBuffer<float4> gRadiance : register(u0);
#else
Texture2D<float4> gPathEnvironment : register(t1, space2);
RWStructuredBuffer<SoftwareGiBouncePath> gBouncePaths : register(u0);
#endif

#include "lighting/indirect/ray_lighting_constants.hlsli"

#if defined(SOFTWARE_GI_BOUNCE_RADIANCE)
#include "lighting/indirect/bounce_lighting.hlsli"
#else
float3 evaluateHitIrradiance(uint index, float3 position, float3 normal, float3 geometric_normal)
{
    float3 irradiance = 0.0;
    if (gHit.lighting.lights.point_radius > 0.0 && (gHit.lighting.lights.point_shadows == 0 || gPointOccluded[index] == kRayTracingMiss))
    {
        const float3 to_light = gHit.lighting.lights.point_position - position;
        const float distance_squared = dot(to_light, to_light);
        const float cosine = dot(to_light, geometric_normal) > 0.0
            ? saturate(dot(to_light, normal) * rsqrt(max(distance_squared, 1e-6))) : 0.0;
        const float cutoff = pointLightCutoff(distance_squared, max(gHit.lighting.lights.point_radius * gHit.lighting.lights.point_radius, 1e-6));
        const float attenuation = pointLightAttenuation(distance_squared, cutoff);
        irradiance += gHit.lighting.lights.point_gain * (cosine * attenuation);
    }
    if (dot(geometric_normal, gHit.lighting.lights.sun_direction) > 0.0 &&
        (gHit.lighting.lights.sun_shadows == 0 || gSunOccluded[index] == kRayTracingMiss))
    {
        irradiance += gHit.lighting.lights.sun_gain * saturate(dot(normal, gHit.lighting.lights.sun_direction));
    }
    return irradiance;
}

#include "lighting/indirect/primary_lighting.hlsli"
#endif

[numthreads(64, 1, 1)]
void computeShader(uint3 id : SV_DispatchThreadID)
{
#if defined(SOFTWARE_GI_BOUNCE_RADIANCE)
    shadeBounce(id.x);
#else
    shadePrimary(id.x);
#endif
}
