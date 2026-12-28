#ifndef BOREAL_BOUNCE_LIGHTING_HLSLI
#define BOREAL_BOUNCE_LIGHTING_HLSLI

void shadeBounce(uint index)
{
    if (index >= gHit.lighting.ray_count)
    {
        return;
    }
    SoftwareGiBouncePath path = { float3(1.0, 1.0, 1.0), float3(0.0, 0.0, 0.0) };
    if (gHit.brdf_bounces != 0 || gHit.lighting.bounce_index > 1)
    {
        path = gBouncePaths[index];
    }
    if (gHit.terminal_bounce != 0)
    {
        // The final segment uses an any-hit query, stored in the sun visibility buffer before it is reused for lighting.
        // Only visibility and incident sky radiance come from the representative. Keep this path's BRDF throughput.
        const uint source = gHit.cached_sky != 0 ? gBrdfSkySources[index] : index;
        const RayTracingRay ray = gRays[source];
        if (ray.max_t > 0.0 && gSunOccluded[source] == kRayTracingMiss)
        {
            path.radiance += path.throughput * gHit.sky_intensity * max(sampleEquirectangular(gPathEnvironment, ray.direction), 0.0);
        }
        gBouncePaths[index] = path;
        return;
    }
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
                gBouncePaths[index] = path;
                return;
            }
            const uint visibility = hitVisibility(index, activeHitLights(position, geometric_normal));
            const float distance = max(dot(position - ray.origin, ray.direction), 1e-4);
            const float log_footprint = getHitMaterialLogFootprint(distance, dot(geometric_normal, ray.direction), kDiffuseMaterialConeSpread);
            float3 normal;
            const HitMaterial material = loadHitMaterial(gTriangles, hit, position, ab, ac, log_footprint, geometric_normal,
                visibility != 0, normal);
            if (visibility != 0)
            {
                path.radiance += path.throughput * evaluateHitDirect(material, visibility, position, normal, -ray.direction);
            }
            // Full BRDF paths apply the weight when choosing the outgoing direction in the generator.
            if (gHit.brdf_bounces == 0) path.throughput *= material.indirect_reflectance;
            if (gHit.merge_sky == 0 && gHit.sky_intensity > 0.0)
            {
                path.radiance += path.throughput * gHit.sky_intensity * gSkyIrradiance[index].rgb;
            }
        }
    }
    gBouncePaths[index] = path;
}

#endif // BOREAL_BOUNCE_LIGHTING_HLSLI
