#ifndef BOREAL_BOUNCE_LIGHTING_HLSLI
#define BOREAL_BOUNCE_LIGHTING_HLSLI

#ifdef SOFTWARE_GI_CONTINUE_BRDF
// Use the material and normal already evaluated at this hit. The random sequence belongs to the outgoing segment.
RayTracingRay continueBrdf(uint index, RayTracingHit hit, RayTracingRay incoming, float3 position, float3 geometric_normal,
    float3 normal, HitMaterial material, inout float3 throughput, inout uint source)
{
    const uint layer = index / gHit.pixel_count;
    const uint sample_index = gHit.sample_offset + layer;
    const float2 xi = bounceSample(index % gHit.pixel_count, sample_index, gHit.lighting.bounce_index + 1u);
    const float3 view = -incoming.direction;
    const float3 shading = correctSpecularNormal(normal, geometric_normal, view);
    const float probability = brdfSpecularProbability(material, clamp(dot(shading, view), kMinSpecularNdotV, 1.0));
    float2 cosine_sample = float2((xi.x - probability) / max(1.0 - probability, 1e-6), xi.y);
    float3 proposal = shading;
    bool shared_cosine = false;
#ifdef SOFTWARE_GI_BRDF_CACHE
    proposal = geometric_normal;
    shared_cosine = xi.x >= probability;
    if (shared_cosine)
    {
        const SkyCacheKey key = makeSkyCacheKey(position, hit.primitive_index, index);
        // Separate owners by local layer, but keep the direction independent of batch boundaries.
        const uint cell_hash = getSkyCacheSlot(key, 0xffffffffu);
        const uint slot_hash = cell_hash ^ (layer * 0x9e3779b9u);
        source = claimSkySample(index, hit, key, slot_hash, layer * gHit.pixel_count, gHit.pixel_count);
        cosine_sample = cellSample(asuint(key.cell), key.primitive, sample_index);
    }
#endif
    const float3 direction = sampleBrdfDirection(view, shading, proposal, material.roughness, xi, probability, cosine_sample);
    throughput *= brdfSampleWeight(material, view, shading, geometric_normal, proposal, direction, probability);
    // A sky representative must still trace for its followers when its own path has zero throughput.
    const bool trace = source == index && (shared_cosine || any(throughput > 0.0));
    const RayTracingRay ray = { position + geometric_normal * kRayOriginBias, kRayOriginBias, direction, trace ? incoming.max_t : 0.0 };
    return ray;
}
#endif

void shadeBounce(uint index)
{
    if (index >= gHit.lighting.ray_count)
    {
        return;
    }
    const bool accumulated = gHit.brdf_bounces != 0 || gHit.lighting.bounce_index > 1;
    SoftwareGiBouncePath path = { float3(1.0, 1.0, 1.0), float3(0.0, 0.0, 0.0) };
#ifdef SOFTWARE_GI_CONTINUE_BRDF
    RayTracingRay continuation = { float3(0.0, 0.0, 0.0), 0.0, float3(0.0, 1.0, 0.0), 0.0 };
    uint source = index;
#else
    if (gHit.terminal_bounce != 0)
    {
        // A blocked representative leaves all accumulated paths unchanged. Only a single-segment
        // Lambert path has no previous writer and must initialize even a blocked or inactive slot.
        const uint source = gHit.cached_sky != 0 ? gBrdfSkySources[index] : index;
        [branch]
        if (gSunOccluded[source] == kRayTracingMiss && gRays[source].max_t > 0.0)
        {
            if (accumulated) path = gBouncePaths[index];
            const float3 direction = gRays[source].direction;
            path.radiance += path.throughput * gHit.sky_intensity * max(sampleEquirectangular(gPathEnvironment, direction), 0.0);
        }
        else if (accumulated)
        {
            return;
        }
        gBouncePaths[index] = path;
        return;
    }
#endif
    if (accumulated) path = gBouncePaths[index];
    const RayTracingRay ray = gRays[index];
    const RayTracingHit hit = gHits[index];
    if (gHit.merge_sky != 0 && ray.max_t > 0.0 && hit.instance == kRayTracingMiss)
    {
        // The continuation samples the environment with the throughput of the preceding surfaces.
        path.radiance += path.throughput * gHit.sky_intensity * max(sampleEquirectangular(gPathEnvironment, ray.direction), 0.0);
    }
    else if (ray.max_t > 0.0 && hit.instance != kRayTracingMiss)
    {
        float3 position, geometric_normal, ab, ac;
        getRayHitSurface(gVertices, hit, position, geometric_normal, ab, ac);
        if (dot(geometric_normal, ray.direction) < 0.0)
        {
            if (isUnlitHit(gTriangles, gMaterials, hit))
            {
                // Unlit surfaces block diffuse transport without erasing earlier lighting.
                path.throughput = 0.0;
            }
            else
            {
                const uint visibility = hitVisibility(index, activeHitLights(position, geometric_normal));
                const float distance = max(dot(position - ray.origin, ray.direction), 1e-4);
                const float log_footprint =
                    getHitMaterialLogFootprint(distance, dot(geometric_normal, ray.direction), kDiffuseMaterialConeSpread);
#ifdef SOFTWARE_GI_CONTINUE_BRDF
                const bool need_normal = true;
#else
                const bool need_normal = visibility != 0;
#endif
                float3 normal;
                const HitMaterial material = loadHitMaterial(gTriangles, hit, position, ab, ac, log_footprint, geometric_normal,
                    need_normal, normal);
                if (visibility != 0)
                {
                    path.radiance += path.throughput * evaluateHitDirect(material, visibility, position, normal, -ray.direction);
                }
#ifdef SOFTWARE_GI_CONTINUE_BRDF
                continuation = continueBrdf(index, hit, ray, position, geometric_normal, normal, material, path.throughput, source);
#else
                // Full BRDF paths apply the weight when choosing the outgoing direction in the generator.
                if (gHit.brdf_bounces == 0) path.throughput *= material.indirect_reflectance;
                if (gHit.merge_sky == 0 && gHit.sky_intensity > 0.0)
                {
                    path.radiance += path.throughput * gHit.sky_intensity * gSkyIrradiance[index].rgb;
                }
#endif
            }
        }
    }
#ifdef SOFTWARE_GI_CONTINUE_BRDF
    gContinuation[index] = continuation;
#ifdef SOFTWARE_GI_BRDF_CACHE
    gSkySources[index] = source;
#endif
#endif
    gBouncePaths[index] = path;
}

#endif // BOREAL_BOUNCE_LIGHTING_HLSLI
