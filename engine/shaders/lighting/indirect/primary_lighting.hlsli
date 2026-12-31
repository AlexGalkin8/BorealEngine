#ifndef BOREAL_PRIMARY_LIGHTING_HLSLI
#define BOREAL_PRIMARY_LIGHTING_HLSLI

#if defined(SOFTWARE_GI_HIT_LIGHTING_CACHE) && !defined(SOFTWARE_GI_SPECULAR) && !defined(SOFTWARE_GI_LOCAL_SHARING)
void publishHitLighting(uint slot, uint4 key, float3 indirect, uint visibility, bool valid)
{
    if (gHit.lighting.lights.point_shadows == 0) visibility |= kPointVisible;
    const HitLightingCacheEntry entry = { key, float4(indirect, valid ? float(visibility + 1u) : 0.0) };
    gHitCacheEntries[slot] = entry;
}

float3 shareHitLighting(uint index, RayTracingHit hit, float3 position, float3 normal, uint active, uint visibility, float3 indirect,
    uint cosine_code, uint probe)
{
#ifdef SOFTWARE_GI_BRDF_CACHE
    // Private GGX proposals, followers and failed claims must not publish a cache entry.
    if (cosine_code == 0 || (gHit.share_bounce_paths != 0 && probe == 0)) return indirect;
#endif
    const SoftwareGiLights lights = gHit.lighting.lights;
    const bool valid = canCachePointVisibility(position, lights, (active & kPointVisible) != 0);
    // The low two bits select lights. The remaining bits identify the unweighted cosine sample.
    visibility |= cosine_code << 2u;
    const uint4 key = getHitLightingCacheKey(hit, position);
    const uint start = getHitLightingCacheIndex(key, gHit.hit_cache_mask);
    // Only a slot's owner can publish visibility. Followers use their own direct lighting
    // and material response, sharing only the incoming diffuse light at this surface.
#ifdef SOFTWARE_GI_ACCUMULATED_BOUNCES
    if (gHit.share_bounce_paths != 0)
    {
#ifdef SOFTWARE_GI_BRDF_CACHE
        // Generation already validated the owner. Check the slot before publishing across shaders.
        const uint slot = (start + probe - 1u) & gHit.hit_cache_mask;
        if (gHitCacheOwners[slot] == index + 1u) publishHitLighting(slot, key, indirect, visibility, valid);
#else
        // Lambert paths have no BRDF sample buffer.
        [loop]
        for (uint i = 0; i < kHitLightingCacheProbes; ++i)
        {
            const uint slot = (start + i) & gHit.hit_cache_mask;
            const uint owner = gHitCacheOwners[slot];
            if (owner == 0) break;
            if (owner == index + 1u)
            {
                // Preclaimed slots must invalidate unshareable visibility left over from the previous frame.
                publishHitLighting(slot, key, indirect, visibility, valid);
                break;
            }
            if (canShareDiffusePath(owner, key, hit, normal)) return gBouncePaths[owner - 1u].radiance;
        }
#endif
        return indirect;
    }
#endif
    if (valid)
    {
        uint previous_owner;
        InterlockedCompareExchange(gHitCacheOwners[start], 0u, kSingleSlotOwner, previous_owner);
        if (previous_owner == 0) publishHitLighting(start, key, indirect, visibility, true);
    }
    return indirect;
}
#endif

float3 shadePrimarySurface(RayTracingHit hit, float3 position, float3 geometric_normal, float3 ab, float3 ac, float3 view,
    float log_footprint, uint visibility, float3 indirect, uint cosine_code)
{
    const bool dark = visibility == 0 && !any(indirect > 0.0);
    const bool unlit = isUnlitHit(gTriangles, gMaterials, hit);
#ifdef SOFTWARE_GI_SPECULAR
    if (dark && !unlit) return 0.0;
#else
    // Match the screen-space diffuse source. Unlit surfaces appear in reflections only.
    if (dark || unlit) return 0.0;
#endif
    // Private BRDF paths already include the material weight. Shared cosine samples still need it below.
    if (!unlit && gHit.brdf_bounces != 0 && visibility == 0 && cosine_code == 0) return indirect;

    float3 shading;
    const HitMaterial material = loadHitMaterial(gTriangles, hit, position, ab, ac, log_footprint, geometric_normal,
        visibility != 0 || cosine_code != 0, shading);
#ifdef SOFTWARE_GI_SPECULAR
    if (unlit) return material.base_color;
#endif
#ifdef SOFTWARE_GI_BRDF_CACHE
    if (cosine_code != 0)
    {
        // Same world direction for every hit on this triangle, but a private material, view and mixture PDF.
        const float3 normal = correctSpecularNormal(shading, geometric_normal, view);
        const float probability = brdfSpecularProbability(material, clamp(dot(normal, view), kMinSpecularNdotV, 1.0));
        const float3 direction = generateDiffuseRay(0.0, geometric_normal, geometric_normal, decodeCosineSample(cosine_code), 0.0, 1.0).direction;
        indirect *= brdfSampleWeight(material, view, normal, geometric_normal, geometric_normal, direction, probability);
    }
#endif
    float3 reflected = gHit.brdf_bounces != 0 ? indirect : material.indirect_reflectance * indirect;
    if (visibility != 0)
    {
        reflected += evaluateHitDirect(material, visibility, position, shading, view);
    }
    return reflected;
}

#ifndef SOFTWARE_GI_SPECULAR
float3 readScreenLighting(uint pixel)
{
    uint width, height;
    gScreenSourceLighting.GetDimensions(width, height);
    const int3 hit_pixel = int3(pixel % width, pixel / width, 0);
    // The source includes the hit material. Resolve applies the receiver material.
    return max(gScreenSourceLighting.Load(hit_pixel).rgb, 0.0);
}
#endif

void shadePrimary(uint pixel_index)
{
    if (pixel_index >= gHit.pixel_count)
    {
        return;
    }
#ifdef SOFTWARE_GI_SPECULAR
    float4 ssr_signal = 0.0;
    float ssr_confidence = 0.0;
    uint width, height;
    gSpecularResponse.GetDimensions(width, height);
    const uint2 trace_pixel = uint2(pixel_index % gHit.trace_width, pixel_index / gHit.trace_width);
    const int3 receiver = int3(getTraceReceiverPixel(trace_pixel, uint2(gHit.trace_width, gHit.trace_height), uint2(width, height)), 0);
    const float4 response = gSpecularResponse.Load(receiver);
    if (gHit.use_ssr_fallback != 0)
    {
        const float4 ssr_hit = gSsrHits.Load(receiver);
        ssr_confidence = saturate(ssr_hit.a);
        if (ssr_confidence > 0.0)
        {
            const float3 reflected = gSsrSourceLighting.SampleLevel(gLinearClampSampler, ssr_hit.xy, 0.0).rgb;
            ssr_signal = float4(max(reflected * response.rgb, 0.0), max(ssr_hit.z, 1e-4));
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
    const float pixel_cone_spread = rcp(max(float(gHit.trace_height), 1.0));
    float4 signal = 0.0;
#ifndef SOFTWARE_GI_SPECULAR
    // Previous windows already contributed hit distances. Their screen colors become
    // available once the last sky window has fed deferred lighting.
    if (gHit.use_screen_hits != 0 && gHit.defer_screen_lighting == 0)
    {
        for (uint i = pixel_index; i < gHit.screen_hit_offset; i += gHit.pixel_count)
        {
            const uint pixel = gScreenHits[i].pixel;
            if (pixel != kRayTracingMiss) signal.rgb += readScreenLighting(pixel);
        }
    }
#endif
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
#else
        const float4 cached = 0.0;
#endif
        const bool cache_hit = cached.w > 0.0;
#ifndef SOFTWARE_GI_SPECULAR
        if (gHit.use_screen_hits != 0)
        {
            const SoftwareGiScreenHit screen_hit = gScreenHits[gHit.screen_hit_offset + index];
            if (screen_hit.pixel != kRayTracingMiss)
            {
                if (gHit.defer_screen_lighting == 0) signal.rgb += readScreenLighting(screen_hit.pixel);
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
        if ((cache_hit || ray.max_t > 0.0) && hit.instance != kRayTracingMiss)
        {
            float3 position, geometric_normal, ab, ac;
            getRayHitSurface(gVertices, hit, position, geometric_normal, ab, ac);
            const float distance = max(dot(position - ray.origin, ray.direction), 1e-4);
#ifdef SOFTWARE_GI_SPECULAR
            hit_distance = distance;
#endif
            if (dot(geometric_normal, ray.direction) < 0.0)
            {
                // A cache hit suppresses shadow/sky rays, but GGX must use this ray's own view and material footprint.
                const uint active = activeHitLights(position, geometric_normal);
                uint visibility;
                float3 indirect = 0.0;
                uint cosine_code = 0;
                uint probe = 0;
                uint path_index = index;
#ifdef SOFTWARE_GI_BRDF_CACHE
                // Read the selected path directly. All receivers still evaluate their own material and view.
                const uint record = gBrdfSamples[index];
                path_index = brdfSampleSource(record, index);
                if (path_index == index)
                {
                    cosine_code = record & kBrdfSampleMask;
                    probe = record >> kBrdfSampleBits;
                }
                else
                {
                    cosine_code = gBrdfSamples[path_index] & kBrdfSampleMask;
                }
#endif
                if (cache_hit)
                {
                    // With Full BRDF the generator either weighted cached incident light or traced a private GGX ray.
#ifdef SOFTWARE_GI_ACCUMULATED_BOUNCES
                    indirect = gHit.brdf_bounces != 0 ? gBouncePaths[index].radiance : cached.rgb;
#else
                    indirect = cached.rgb;
#endif
                    visibility = active & ((uint(cached.w) - 1u) & 3u);
                }
                else
                {
                    visibility = hitVisibility(index, active);
#ifdef SOFTWARE_GI_ACCUMULATED_BOUNCES
                    indirect = gBouncePaths[path_index].radiance;
#endif
                    if (gHit.sky_intensity > 0.0)
                    {
                        indirect += gHit.sky_intensity * gSkyIrradiance[index].rgb;
                    }
                }
#if defined(SOFTWARE_GI_HIT_LIGHTING_CACHE) && !defined(SOFTWARE_GI_SPECULAR) && !defined(SOFTWARE_GI_LOCAL_SHARING)
                indirect = shareHitLighting(index, hit, position, geometric_normal, active, visibility, indirect, cosine_code, probe);
#endif
                const float log_footprint = getHitMaterialLogFootprint(distance, dot(geometric_normal, ray.direction), material_cone_spread);
                const float3 reflected = shadePrimarySurface(hit, position, geometric_normal, ab, ac, -ray.direction, log_footprint,
                    visibility, indirect, cosine_code);
#ifdef SOFTWARE_GI_SPECULAR
                signal.rgb += gSpecularWeights[index].rgb * reflected;
#else
                signal.rgb += reflected;
#endif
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
            // A primary miss sees the environment directly, independently of the separate sky bounce buffer.
            const float3 sky = max(sampleEquirectangular(gSpecularEnvironment, ray.direction), 0.0);
            signal.rgb += gSpecularWeights[index].rgb * (gHit.specular_sky_intensity * sky);
        }
#endif
        signal.w += track_hit_distance ? hit_distance : 0.0;
    }
#ifdef SOFTWARE_GI_SPECULAR
    // Only the traced receiver uses GGX VNDF weights. Missing response data leaves the factor at unity.
    signal.rgb *= max(response.a, 1.0);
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
