#if defined(SOFTWARE_GI_PIXEL_RADIANCE) == defined(SOFTWARE_GI_BOUNCE_RADIANCE)
#error Hit lighting requires exactly one primary or bounce radiance variant.
#endif

#include "lighting/indirect/raytraced_gi.hlsli"
#include "common/shader_constants.hlsli"
#include "lighting/denoising/reblur_distance.hlsli"
#include "lighting/direct/point_light_data.hlsli"
#include "lighting/pbr_lighting.hlsli"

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
#if defined(SOFTWARE_GI_HIT_LIGHTING_CACHE) && !defined(SOFTWARE_GI_SPECULAR)
#include "lighting/indirect/brdf_bounce.hlsli"
StructuredBuffer<uint> gBrdfSamples : register(t1, space1);
#endif
#endif

StructuredBuffer<float4> gSkyIrradiance : register(t0, space2);

#ifdef SOFTWARE_GI_PIXEL_RADIANCE
#ifdef SOFTWARE_GI_HIT_LIGHTING_CACHE
#include "lighting/indirect/hit_lighting_cache.hlsli"
#ifdef SOFTWARE_GI_SPECULAR
StructuredBuffer<float4> gCachedHitLighting : register(t0, space3);
#else
RWBuffer<uint> gHitCacheOwners : register(u0, space3);
#ifndef SOFTWARE_GI_LOCAL_SHARING
RWStructuredBuffer<HitLightingCacheEntry> gHitCacheEntries : register(u1, space3);
#endif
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
StructuredBuffer<uint> gBrdfSkySources : register(t2, space2);
RWStructuredBuffer<SoftwareGiBouncePath> gBouncePaths : register(u0);
#ifdef SOFTWARE_GI_CONTINUE_BRDF
#include "lighting/indirect/brdf_bounce.hlsli"
RWStructuredBuffer<RayTracingRay> gContinuation : register(u1);
#ifdef SOFTWARE_GI_BRDF_CACHE
#include "lighting/diffuse/sky_bounce_cache.hlsli"
RWBuffer<uint> gHitCacheOwners : register(u2);
RWStructuredBuffer<uint> gSkySources : register(u3);
#include "lighting/indirect/bounce_sharing.hlsli"
#endif
#endif
#endif

#include "lighting/indirect/ray_lighting_constants.hlsli"

static const uint kSunVisible = 1u;
static const uint kPointVisible = 2u;

uint activeHitLights(float3 position, float3 geometric_normal)
{
    const SoftwareGiLights lights = gHit.lighting.lights;
    uint mask = 0;
    if (any(lights.sun_gain > 0.0) && dot(geometric_normal, lights.sun_direction) > 0.0)
        mask |= kSunVisible;
    const float3 to_light = lights.point_position - position;
    const float distance_squared = dot(to_light, to_light);
    if (lights.point_radius > 0.0 && distance_squared > 0.0 && distance_squared < lights.point_radius * lights.point_radius &&
        dot(geometric_normal, to_light) > 0.0)
    {
        const float3 origin = position + geometric_normal * kRayOriginBias;
        if (lights.point_shadows == 0 || canTracePointShadow(lights.point_position - origin, geometric_normal, lights.point_radius))
            mask |= kPointVisible;
    }
    return mask;
}

uint hitVisibility(uint index, uint active)
{
    const SoftwareGiLights lights = gHit.lighting.lights;
    if ((active & kSunVisible) != 0 && lights.sun_shadows != 0 && gSunOccluded[index] != kRayTracingMiss)
        active &= ~kSunVisible;
    if ((active & kPointVisible) != 0 && lights.point_shadows != 0 && gPointOccluded[index] != kRayTracingMiss)
        active &= ~kPointVisible;
    return active;
}

float3 evaluateHitDirect(HitMaterial material, uint visibility, float3 position, float3 normal, float3 view)
{
    const SoftwareGiLights lights = gHit.lighting.lights;
    float3 diffuse;
    float3 radiance = 0.0;
    if ((visibility & kSunVisible) != 0)
    {
        radiance += lights.sun_gain * calculatePBRLighting(normal, view, lights.sun_direction, material.diffuse_color,
            material.roughness, material.f0, saturate(dot(normal, lights.sun_direction)), diffuse);
    }
    if ((visibility & kPointVisible) != 0)
    {
        const float3 to_light = lights.point_position - position;
        const float distance_squared = dot(to_light, to_light);
        const float radius_squared = lights.point_radius * lights.point_radius;
        const float3 direction = to_light * rsqrt(distance_squared);
        const float attenuation = pointLightAttenuation(distance_squared, pointLightCutoff(distance_squared, radius_squared));
        radiance += lights.point_gain * attenuation * calculatePBRLighting(normal, view, direction, material.diffuse_color,
            material.roughness, material.f0, saturate(dot(normal, direction)), diffuse);
    }
    return radiance;
}

#if defined(SOFTWARE_GI_BOUNCE_RADIANCE)
#include "lighting/indirect/bounce_lighting.hlsli"
#else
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
