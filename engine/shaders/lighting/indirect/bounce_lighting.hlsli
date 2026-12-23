#ifndef BOREAL_BOUNCE_LIGHTING_HLSLI
#define BOREAL_BOUNCE_LIGHTING_HLSLI

void shadeBounce(uint index)
{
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

#endif // BOREAL_BOUNCE_LIGHTING_HLSLI
