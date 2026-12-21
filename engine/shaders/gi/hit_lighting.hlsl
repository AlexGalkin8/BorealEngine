#include "gi/raytraced_gi.hlsli"
#include "shader_constants.hlsli"

StructuredBuffer<RayTracingRay> gRays : register(t0);
StructuredBuffer<RayTracingHit> gHits : register(t1);
StructuredBuffer<float3> gVertices : register(t2);

StructuredBuffer<RaySurfaceTriangle> gTriangles : register(t3);
StructuredBuffer<uint> gPointOccluded : register(t4);
StructuredBuffer<uint> gSunOccluded : register(t5);

#include "ray_material.hlsli"

#ifdef SOFTWARE_GI_ACCUMULATED_BOUNCES
StructuredBuffer<SoftwareGiBouncePath> gBouncePaths : register(t0, space1);
#endif

#if defined(SOFTWARE_GI_PIXEL_RADIANCE) || defined(SOFTWARE_GI_BOUNCE_RADIANCE)
StructuredBuffer<float4> gSkyIrradiance : register(t0, space2);
#endif

#ifdef SOFTWARE_GI_PIXEL_RADIANCE
#ifdef SOFTWARE_GI_HIT_LIGHTING_CACHE
#include "gi/hit_lighting_cache.hlsli"
#ifdef SOFTWARE_GI_SPECULAR
StructuredBuffer<float4> gCachedHitLighting : register(t0, space3);
#else
RWBuffer<uint> gHitCacheOwners : register(u0, space3);
RWStructuredBuffer<HitLightingCacheEntry> gHitCacheEntries : register(u1, space3);
#endif
#endif
#ifdef SOFTWARE_GI_SPECULAR
#include "environment_sampling.hlsli"
#include "space_transform.hlsli"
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
#elif defined(SOFTWARE_GI_BOUNCE_RADIANCE)
#include "environment_sampling.hlsli"
Texture2D<float4> gPathEnvironment : register(t1, space2);
RWStructuredBuffer<SoftwareGiBouncePath> gBouncePaths : register(u0);
#endif

#include "gi/ray_lighting_constants.hlsli"

float3 evaluateHitIrradiance(uint index, float3 position, float3 normal, float3 geometric_normal)
{
    float3 irradiance = 0.0;
    if (gPointRadius > 0.0 && (gPointShadows == 0 || gPointOccluded[index] == kRayTracingMiss))
    {
        const float3 to_light = gPointPosition - position;
        const float distance_squared = dot(to_light, to_light);
        const float cosine = dot(to_light, geometric_normal) > 0.0
            ? saturate(dot(to_light, normal) * rsqrt(max(distance_squared, 1e-6))) : 0.0;
        const float cutoff = saturate(1.0 - distance_squared / max(gPointRadius * gPointRadius, 1e-6));
        const float attenuation = cutoff * cutoff / max(distance_squared, 0.01);
        irradiance += gPointGain * (cosine * attenuation);
    }
    if (dot(geometric_normal, gSunDirection) > 0.0 && (gSunShadows == 0 || gSunOccluded[index] == kRayTracingMiss))
    {
        irradiance += gSunGain * saturate(dot(normal, gSunDirection));
    }
    return irradiance;
}

#if defined(SOFTWARE_GI_BOUNCE_RADIANCE)
[numthreads(64, 1, 1)]
void computeShader(uint3 id : SV_DispatchThreadID)
{
    const uint index = id.x;
    if (index >= gRayCount)
    {
        return;
    }
    SoftwareGiBouncePath path = { float3(1.0, 1.0, 1.0), float3(0.0, 0.0, 0.0) };
    if (gBounceIndex > 1)
    {
        path = gBouncePaths[index];
    }
    const RayTracingRay ray = gRays[index];
    if (gTerminalBounce != 0)
    {
        // The final segment uses an any-hit query, stored in the sun visibility buffer before it is reused for lighting.
        if (ray.max_t > 0.0 && gSunOccluded[index] == kRayTracingMiss)
        {
            path.radiance += path.throughput * gSkyIntensity * max(sampleEquirectangular(gPathEnvironment, ray.direction), 0.0);
        }
        gBouncePaths[index] = path;
        return;
    }
    const RayTracingHit hit = gHits[index];
    if (gMergeSky != 0 && ray.max_t > 0.0 && hit.instance == kRayTracingMiss)
    {
        // A cosine-weighted continuation samples the environment with the throughput of the preceding surfaces.
        path.radiance += path.throughput * gSkyIntensity * max(sampleEquirectangular(gPathEnvironment, ray.direction), 0.0);
    }
    else if (ray.max_t > 0.0 && hit.instance != kRayTracingMiss)
    {
        float3 position, geometric_normal, ab, ac;
        getRayHitSurface(gVertices, hit, position, geometric_normal, ab, ac);
        if (dot(geometric_normal, ray.direction) < 0.0)
        {
            const float3 normal = getRayHitShadingNormal(gTriangles, gMaterials, gSurfaceVertices, hit, geometric_normal);
            // Cosine-weighted sampling cancels the Lambert cosine and 1/pi in the sampling weight.
            const float distance = max(dot(position - ray.origin, ray.direction), 1e-4);
            const float log_footprint = getHitMaterialLogFootprint(distance, dot(geometric_normal, ray.direction), kDiffuseMaterialConeSpread);
            path.throughput *= getHitDiffuseReflectance(gTriangles, hit, ab, ac, log_footprint);
            float3 incoming = 0.0;
            if (dot(geometric_normal, gSunDirection) > 0.0 && (gSunShadows == 0 || gSunOccluded[index] == kRayTracingMiss))
            {
                const float cosine = saturate(dot(normal, gSunDirection));
                incoming = gSunGain * (cosine / kPi);
            }
            if (gMergeSky == 0 && gSkyIntensity > 0.0)
            {
                // Sky rays already integrate irradiance divided by pi at this hit.
                incoming += gSkyIntensity * gSkyIrradiance[index].rgb;
            }
            path.radiance += path.throughput * incoming;
        }
    }
    gBouncePaths[index] = path;
}
#elif defined(SOFTWARE_GI_PIXEL_RADIANCE)
[numthreads(64, 1, 1)]
void computeShader(uint3 id : SV_DispatchThreadID)
{
    const uint pixel_index = id.x;
    if (pixel_index >= gPixelCount)
    {
        return;
    }
#ifdef SOFTWARE_GI_SPECULAR
    float4 ssr_signal = 0.0;
    float ssr_confidence = 0.0;
    if (gUseSsrFallback != 0)
    {
        uint width, height;
        gSsrHits.GetDimensions(width, height);
        const uint2 trace_pixel = uint2(pixel_index % gTraceSize.x, pixel_index / gTraceSize.x);
        const int3 receiver = int3(getTraceReceiverPixel(trace_pixel, gTraceSize, uint2(width, height)), 0);
        const float4 ssr_hit = gSsrHits.Load(receiver);
        ssr_confidence = saturate(ssr_hit.a);
        if (ssr_confidence > 0.0)
        {
            const float3 reflected = gSsrSourceLighting.SampleLevel(gLinearClampSampler, ssr_hit.xy, 0.0).rgb;
            ssr_signal = float4(max(reflected * gSpecularResponse.Load(receiver).rgb, 0.0), max(ssr_hit.z, 1e-4));
            if (ssr_confidence >= kSoftwareSpecularSsrMinConfidence)
            {
                // Confident screen hits have already skipped all software rays.
                gRadiance[pixel_index] = ssr_signal;
                return;
            }
        }
    }
#endif
    const bool track_hit_distance = gPixelDenoiser != 0;
    const bool reblur = gPixelDenoiser == 1;
    const float view_z = abs(dot(gRays[pixel_index].origin, gViewDepthDirection) + gViewDepthOffset);
    // Diffuse REBLUR packs hit distance here. Specular REBLUR needs the receiver roughness, so it packs distance at its input.
    const float inverse_hit_distance_range = rcp(3.0 + 0.1 * view_z);
    const float pixel_cone_spread = rcp(max(float(gTraceSize.y), 1.0));
    float4 signal = 0.0;
    for (uint index = pixel_index; index < gRayCount; index += gPixelCount)
    {
#ifdef SOFTWARE_GI_SPECULAR
        const float roughness = gSpecularWeights[index].w;
        const float material_cone_spread = max(pixel_cone_spread, kDiffuseMaterialConeSpread * roughness * roughness);
#else
        const float material_cone_spread = max(pixel_cone_spread, kDiffuseMaterialConeSpread);
#endif
#if defined(SOFTWARE_GI_HIT_LIGHTING_CACHE) && defined(SOFTWARE_GI_SPECULAR)
        const float4 cached = gCachedHitLighting[index];
        if (cached.w > 0.0)
        {
            // Reuse incoming lighting, but evaluate the hit material with this ray's footprint.
            if (any(cached.rgb > 0.0))
            {
                const RayTracingRay cached_ray = gRays[index];
                const RayTracingHit cached_hit = gHits[index];
                float3 position, geometric_normal, ab, ac;
                getRayHitSurface(gVertices, cached_hit, position, geometric_normal, ab, ac);
                const float log_footprint = getHitMaterialLogFootprint(cached.w, dot(geometric_normal, cached_ray.direction), material_cone_spread);
                signal.rgb += gSpecularWeights[index].rgb * getHitDiffuseReflectance(gTriangles, cached_hit, ab, ac, log_footprint) * cached.rgb;
            }
            signal.w += track_hit_distance ? cached.w : 0.0;
            continue;
        }
#endif
#ifndef SOFTWARE_GI_SPECULAR
        if (gUseScreenHits != 0)
        {
            const SoftwareGiScreenHit screen_hit = gScreenHits[index];
            if (screen_hit.pixel != kRayTracingMiss)
            {
                uint width, height;
                gScreenSourceLighting.GetDimensions(width, height);
                const int3 hit_pixel = int3(screen_hit.pixel % width, screen_hit.pixel / width, 0);
                // Screen lighting stores diffuse direct light, reflected sky lighting and emission.
                // It already includes the hit material, so only the receiver material is applied during resolve.
                signal.rgb += max(gScreenSourceLighting.Load(hit_pixel).rgb, 0.0);
                if (track_hit_distance)
                {
                    signal.w += reblur ? saturate(screen_hit.distance * inverse_hit_distance_range) : screen_hit.distance;
                }
                continue;
            }
        }
#endif
        const RayTracingRay ray = gRays[index];
        const RayTracingHit hit = gHits[index];
#ifdef SOFTWARE_GI_SPECULAR
        // A rejected GGX direction has no sample, while an environment hit is effectively at infinity.
        float hit_distance = ray.max_t > 0.0 ? 65504.0 : 0.0;
#else
        float hit_distance = reblur ? 1.0 : ray.max_t;
#endif
        if (ray.max_t > 0.0 && hit.instance != kRayTracingMiss)
        {
            float3 position, geometric_normal, ab, ac;
            getRayHitSurface(gVertices, hit, position, geometric_normal, ab, ac);
            const float distance = max(dot(position - ray.origin, ray.direction), 1e-4);
#ifdef SOFTWARE_GI_SPECULAR
            hit_distance = distance;
#endif
            if (dot(geometric_normal, ray.direction) < 0.0)
            {
                const float3 normal = getRayHitShadingNormal(gTriangles, gMaterials, gSurfaceVertices, hit, geometric_normal);
                float3 incoming = evaluateHitIrradiance(index, position, normal, geometric_normal) / kPi;
#ifdef SOFTWARE_GI_ACCUMULATED_BOUNCES
                incoming += gBouncePaths[index].radiance;
#endif
                if (gSkyIntensity > 0.0)
                {
                    incoming += gSkyIntensity * gSkyIrradiance[index].rgb;
                }
                const float log_footprint = getHitMaterialLogFootprint(distance, dot(geometric_normal, ray.direction), material_cone_spread);
                const float3 reflected = any(incoming > 0.0) ? getHitDiffuseReflectance(gTriangles, hit, ab, ac, log_footprint) * incoming : 0.0;
#if defined(SOFTWARE_GI_HIT_LIGHTING_CACHE) && !defined(SOFTWARE_GI_SPECULAR)
                const uint4 key = getHitLightingCacheKey(hit, position);
                const uint slot = getHitLightingCacheIndex(key, gHitCacheMask);
                uint previous_owner;
                InterlockedCompareExchange(gHitCacheOwners[slot], 0u, 1u, previous_owner);
                if (previous_owner == 0)
                {
                    const HitLightingCacheEntry entry = { key, float4(incoming, 0.0) };
                    gHitCacheEntries[slot] = entry;
                }
#endif
                if (any(incoming > 0.0))
                {
#ifdef SOFTWARE_GI_SPECULAR
                    signal.rgb += gSpecularWeights[index].rgb * reflected;
#else
                    signal.rgb += reflected;
#endif
                }
#ifndef SOFTWARE_GI_SPECULAR
                if (track_hit_distance)
                {
                    // Distance describes the bounce geometry even when that surface is in shadow.
                    hit_distance = reblur ? saturate(distance * inverse_hit_distance_range) : distance;
                }
#endif
            }
        }
#ifdef SOFTWARE_GI_SPECULAR
        else if (ray.max_t > 0.0)
        {
            signal.rgb += gSpecularWeights[index].rgb * max(sampleEquirectangular(gSpecularEnvironment, ray.direction), 0.0);
        }
#endif
        signal.w += track_hit_distance ? hit_distance : 0.0;
    }
#ifdef SOFTWARE_GI_SPECULAR
    if (ssr_confidence > 0.0)
    {
        // Both inputs contain receiver-weighted HDR radiance. Blend before temporal and spatial filtering.
        signal.rgb = lerp(signal.rgb, ssr_signal.rgb, ssr_confidence);
        // REBLUR needs a representative hit distance. Use the dominant sample, including its sky-miss sentinel.
        if (ssr_confidence >= 0.5 || signal.w <= 0.0)
        {
            signal.w = ssr_signal.w;
        }
    }
#endif
    if (gAccumulateSamples != 0)
    {
        signal += gRadiance[pixel_index];
    }
    gRadiance[pixel_index] = signal;
}
#endif
