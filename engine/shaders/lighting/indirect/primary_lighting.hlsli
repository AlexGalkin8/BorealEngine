#ifndef BOREAL_PRIMARY_LIGHTING_HLSLI
#define BOREAL_PRIMARY_LIGHTING_HLSLI

void shadePrimary(uint pixel_index)
{
    if (pixel_index >= gHit.pixel_count)
    {
        return;
    }
#ifdef SOFTWARE_GI_SPECULAR
    float4 ssr_signal = 0.0;
    float ssr_confidence = 0.0;
    if (gHit.use_ssr_fallback != 0)
    {
        uint width, height;
        gSsrHits.GetDimensions(width, height);
        const uint2 trace_pixel = uint2(pixel_index % uint2(gHit.trace_width, gHit.trace_height).x, pixel_index / uint2(gHit.trace_width, gHit.trace_height).x);
        const int3 receiver = int3(getTraceReceiverPixel(trace_pixel, uint2(gHit.trace_width, gHit.trace_height), uint2(width, height)), 0);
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
    const bool track_hit_distance = gHit.denoiser != 0;
    const bool reblur = gHit.denoiser == 1;
    const float view_z = abs(dot(gRays[pixel_index].origin, gHit.view_depth_direction) + gHit.view_depth_offset);
    // Diffuse REBLUR packs hit distance here. Specular REBLUR needs the receiver roughness, so it packs distance at its input.
    const float inverse_hit_distance_range = rcp(reblurDistanceRange(view_z));
    const float pixel_cone_spread = rcp(max(float(uint2(gHit.trace_width, gHit.trace_height).y), 1.0));
    float4 signal = 0.0;
    for (uint index = pixel_index; index < gHit.lighting.ray_count; index += gHit.pixel_count)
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
        if (gHit.use_screen_hits != 0)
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
                if (gHit.sky_intensity > 0.0)
                {
                    incoming += gHit.sky_intensity * gSkyIrradiance[index].rgb;
                }
                const float log_footprint = getHitMaterialLogFootprint(distance, dot(geometric_normal, ray.direction), material_cone_spread);
                const float3 reflected = any(incoming > 0.0) ? getHitDiffuseReflectance(gTriangles, hit, ab, ac, log_footprint) * incoming : 0.0;
#if defined(SOFTWARE_GI_HIT_LIGHTING_CACHE) && !defined(SOFTWARE_GI_SPECULAR)
                const uint4 key = getHitLightingCacheKey(hit, position);
                const uint slot = getHitLightingCacheIndex(key, gHit.hit_cache_mask);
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
    if (gHit.accumulate != 0)
    {
        signal += gRadiance[pixel_index];
    }
    gRadiance[pixel_index] = signal;
}

#endif // BOREAL_PRIMARY_LIGHTING_HLSLI
