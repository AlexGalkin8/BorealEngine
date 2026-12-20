#include "gi/software_gi_common.hlsli"
#include "shader_constants.hlsli"

StructuredBuffer<SoftwareGiRay> gRays : register(t0);
StructuredBuffer<SoftwareGiHit> gHits : register(t1);
StructuredBuffer<float3> gVertices : register(t2);

#if defined(SOFTWARE_GI_BOUNCE_RAYS)
StructuredBuffer<SoftwareGiSurfaceTriangle> gTriangles : register(t3);
StructuredBuffer<SoftwareGiSurfaceMaterial> gMaterials : register(t4);
StructuredBuffer<SoftwareGiSurfaceVertex> gSurfaceVertices : register(t5);
RWStructuredBuffer<SoftwareGiRay> gBounceRays : register(u0);
#elif defined(SOFTWARE_GI_SHADOW_RAYS)
RWStructuredBuffer<SoftwareGiRay> gShadowRays : register(u0);
#else
#define BOREAL_MESH_MATERIAL_NO_BINDINGS
#include "mesh_material.hlsli"

StructuredBuffer<SoftwareGiSurfaceTriangle> gTriangles : register(t3);
StructuredBuffer<uint> gPointOccluded : register(t4);
StructuredBuffer<uint> gSunOccluded : register(t5);
StructuredBuffer<SoftwareGiSurfaceMaterial> gMaterials : register(t6);
StructuredBuffer<SoftwareGiSurfaceVertex> gSurfaceVertices : register(t7);
Texture2D<float4> gMaterialTextures[] : register(t8);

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
#else
RWStructuredBuffer<SoftwareGiProbe> gProbes : register(u0);
#endif
#endif

#ifdef SOFTWARE_GI_BOUNCE_RAYS
cbuffer SoftwareGiBounce : register(b0)
{
    uint gPixelCount;
    uint gRayCount;
    uint gSampleOffset;
    uint gBounceIndex;
}
#else
cbuffer SoftwareGiLight : register(b0)
{
    float3 gPointPosition;
    float gPointRadius;
    float3 gPointGain;
    uint gPointShadows;
    float3 gSunDirection;
    uint gSunShadows;
    float3 gSunGain;
    float gSunTraceDistance;
    uint gRaysPerProbe;
    uint gRayCount;
    uint gTraceSun;
    uint gBounceIndex;
#ifdef SOFTWARE_GI_PIXEL_RADIANCE
    uint gPixelCount;
    uint gAccumulateSamples;
    uint gPixelDenoiser;
    float gViewDepthOffset;
    float3 gViewDepthDirection;
    float gSkyIntensity;
    uint2 gTraceSize;
    uint gUseSsrFallback;
    uint gUseScreenHits;
    uint gHitCacheMask;
#elif defined(SOFTWARE_GI_BOUNCE_RADIANCE)
    float gSkyIntensity;
    uint gMergeSky;
    uint gTerminalBounce;
    uint gTerminalAnyHit;
#endif
}
#endif

#if defined(SOFTWARE_GI_BOUNCE_RAYS)
[numthreads(64, 1, 1)]
void computeShader(uint3 id : SV_DispatchThreadID)
{
    const uint index = id.x;
    if (index >= gRayCount)
    {
        return;
    }
    const SoftwareGiRay incoming = gRays[index];
    const SoftwareGiHit hit = gHits[index];
    SoftwareGiRay ray = { float3(0.0, 0.0, 0.0), 0.0, float3(0.0, 1.0, 0.0), 0.0 };
    if (incoming.max_t > 0.0 && hit.instance != kSoftwareGiMiss)
    {
        float3 position, geometric_normal;
        getSoftwareGiHitSurface(gVertices, hit, position, geometric_normal);
        if (dot(geometric_normal, incoming.direction) < 0.0)
        {
            // Use a separate sequence at each depth, indexed by the absolute sample number.
            const uint pixel_index = index % gPixelCount;
            const uint sample_index = gSampleOffset + index / gPixelCount;
            uint hash = (pixel_index * 747796405u) ^ (sample_index * 2891336453u + gBounceIndex * 277803737u);
            hash = (hash ^ (hash >> 16)) * 2246822519u;
            hash ^= hash >> 13;
            const float2 xi = (float2(hash & 65535u, hash >> 16) + 0.5) / 65536.0;
            const float3 normal = getSoftwareGiHitShadingNormal(gTriangles, gMaterials, gSurfaceVertices, hit, geometric_normal);
            ray = generateSoftwareGiDiffuseRay(position + geometric_normal * kSoftwareGiRayBias, normal, geometric_normal,
                xi, kSoftwareGiRayBias, incoming.max_t);
        }
    }
    gBounceRays[index] = ray;
}
#elif defined(SOFTWARE_GI_SHADOW_RAYS)
[numthreads(64, 1, 1)]
void computeShader(uint3 id : SV_DispatchThreadID)
{
    const uint index = id.x;
    if (index >= gRayCount)
    {
        return;
    }
    const SoftwareGiHit hit = gHits[index];
    SoftwareGiRay shadow = { float3(0.0, 0.0, 0.0), 0.0, float3(0.0, 1.0, 0.0), 0.0 };
    if (gRays[index].max_t > 0.0 && hit.instance != kSoftwareGiMiss)
    {
        float3 position, normal;
        getSoftwareGiHitSurface(gVertices, hit, position, normal);
        if (dot(normal, gRays[index].direction) < 0.0)
        {
            shadow.origin = position + normal * kSoftwareGiRayBias;
            if (gTraceSun != 0)
            {
                if (dot(normal, gSunDirection) > 0.0)
                {
                    // The BVH bounds diagonal covers all possible blockers from a hit inside the scene.
                    shadow.min_t = kSoftwareGiRayBias;
                    shadow.direction = gSunDirection;
                    shadow.max_t = gSunTraceDistance;
                }
            }
            else
            {
                const float3 to_light = gPointPosition - shadow.origin;
                const float distance = length(to_light);
                if (distance > 2.0 * kSoftwareGiRayBias && distance < gPointRadius && dot(normal, to_light) > 0.0)
                {
                    shadow.min_t = kSoftwareGiRayBias;
                    shadow.direction = to_light / distance;
                    shadow.max_t = distance - kSoftwareGiRayBias;
                }
            }
        }
    }
    gShadowRays[index] = shadow;
}
#else

// Approximate a diffuse ray's angular footprint. Specular rays use the trace
// pixel footprint and receiver roughness to select a narrower cone.
static const float kDiffuseMaterialConeSpread = 1.0 / 64.0;

float getHitMaterialLogFootprint(float distance, float incidence, float cone_spread)
{
    const float width = distance * cone_spread / max(abs(incidence), 0.25);
    return log2(max(width, 1e-5));
}

float getHitMaterialMip(Texture2D<float4> texture_source, float2 uv_ab, float2 uv_ac,
    float3 gradient_b, float3 gradient_c, float log_footprint)
{
    uint width, height, mip_count;
    texture_source.GetDimensions(0, width, height, mip_count);
    if (mip_count <= 1)
    {
        return 0.0;
    }

    // Convert the world-space footprint to texels using the triangle's UV gradients.
    const float2 dimensions = float2(width, height);
    const float2 texel_ab = uv_ab * dimensions;
    const float2 texel_ac = uv_ac * dimensions;
    const float3 gradient_u = texel_ab.x * gradient_b + texel_ac.x * gradient_c;
    const float3 gradient_v = texel_ab.y * gradient_b + texel_ac.y * gradient_c;
    const float density_squared = max(dot(gradient_u, gradient_u), dot(gradient_v, gradient_v));
    const float mip = log_footprint + 0.5 * log2(max(density_squared, 1e-20));
    return clamp(mip, 0.0, float(mip_count - 1));
}

float3 getHitDiffuseReflectance(SoftwareGiHit hit, float3 ab, float3 ac, float log_footprint)
{
    const SoftwareGiSurfaceTriangle hit_triangle = gTriangles[hit.primitive_index];
    const SoftwareGiSurfaceMaterial material = gMaterials[hit_triangle.material];
    const SoftwareGiSurfaceVertex a = gSurfaceVertices[hit_triangle.vertices.x];
    const SoftwareGiSurfaceVertex b = gSurfaceVertices[hit_triangle.vertices.y];
    const SoftwareGiSurfaceVertex c = gSurfaceVertices[hit_triangle.vertices.z];
    const float3 weights = float3(1.0 - hit.uv.x - hit.uv.y, hit.uv);

    float3 base_color = material.base_color_factor * (a.color * weights.x + b.color * weights.y + c.color * weights.z);
    float metallic = material.metallic_factor;
    if (material.base_color_texture == 0 && material.metallic_texture == 0)
    {
        return base_color * ((1.0 - saturate(metallic)) * 0.96);
    }

    // Gradients of the two non-origin barycentric coordinates on the world-space triangle.
    const float3 area_normal = cross(ab, ac);
    const float inverse_area_squared = rcp(max(dot(area_normal, area_normal), 1e-20));
    const float3 gradient_b = cross(ac, area_normal) * inverse_area_squared;
    const float3 gradient_c = cross(area_normal, ab) * inverse_area_squared;
    if (material.base_color_texture != 0)
    {
        const float2 uv = a.base_uv * weights.x + b.base_uv * weights.y + c.base_uv * weights.z;
        const Texture2D<float4> texture_source = gMaterialTextures[NonUniformResourceIndex(material.base_color_texture)];
        const float mip = getHitMaterialMip(texture_source, b.base_uv - a.base_uv, c.base_uv - a.base_uv,
            gradient_b, gradient_c, log_footprint);
        // The same sRGB view and trilinear samplers are used by the G-buffer.
        if ((material.flags & kMaterialFlagClampBaseColorU) != 0)
        {
            base_color *= texture_source.SampleLevel(gLinearClampUSampler, uv, mip).rgb;
        }
        else
        {
            base_color *= texture_source.SampleLevel(gLinearWrapSampler, uv, mip).rgb;
        }
    }

    if (material.metallic_texture != 0)
    {
        const float2 uv = a.metallic_uv * weights.x + b.metallic_uv * weights.y + c.metallic_uv * weights.z;
        const Texture2D<float4> texture_source = gMaterialTextures[NonUniformResourceIndex(material.metallic_texture)];
        const float mip = getHitMaterialMip(texture_source, b.metallic_uv - a.metallic_uv, c.metallic_uv - a.metallic_uv,
            gradient_b, gradient_c, log_footprint);
        metallic *= texture_source.SampleLevel(gLinearWrapSampler, uv, mip).b;
    }
    return base_color * ((1.0 - saturate(metallic)) * 0.96);
}

float3 evaluateHitIrradiance(uint index, float3 position, float3 normal, float3 geometric_normal)
{
    float3 irradiance = 0.0;
    if (gPointRadius > 0.0 && (gPointShadows == 0 || gPointOccluded[index] == kSoftwareGiMiss))
    {
        const float3 to_light = gPointPosition - position;
        const float distance_squared = dot(to_light, to_light);
        const float cosine = dot(to_light, geometric_normal) > 0.0
            ? saturate(dot(to_light, normal) * rsqrt(max(distance_squared, 1e-6))) : 0.0;
        const float cutoff = saturate(1.0 - distance_squared / max(gPointRadius * gPointRadius, 1e-6));
        const float attenuation = cutoff * cutoff / max(distance_squared, 0.01);
        irradiance += gPointGain * (cosine * attenuation);
    }
    if (dot(geometric_normal, gSunDirection) > 0.0 && (gSunShadows == 0 || gSunOccluded[index] == kSoftwareGiMiss))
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
    const SoftwareGiRay ray = gRays[index];
    if (gTerminalAnyHit != 0)
    {
        // The final segment uses an any-hit query, stored in the sun visibility buffer before it is reused for lighting.
        if (ray.max_t > 0.0 && gSunOccluded[index] == kSoftwareGiMiss)
        {
            path.radiance += path.throughput * gSkyIntensity * max(sampleEquirectangular(gPathEnvironment, ray.direction), 0.0);
        }
        gBouncePaths[index] = path;
        return;
    }
    const SoftwareGiHit hit = gHits[index];
    if (gMergeSky != 0 && ray.max_t > 0.0 && hit.instance == kSoftwareGiMiss)
    {
        // A cosine-weighted continuation samples the environment with the throughput of the preceding surfaces.
        path.radiance += path.throughput * gSkyIntensity * max(sampleEquirectangular(gPathEnvironment, ray.direction), 0.0);
    }
    else if (gTerminalBounce == 0 && ray.max_t > 0.0 && hit.instance != kSoftwareGiMiss)
    {
        float3 position, geometric_normal, ab, ac;
        getSoftwareGiHitSurface(gVertices, hit, position, geometric_normal, ab, ac);
        if (dot(geometric_normal, ray.direction) < 0.0)
        {
            const float3 normal = getSoftwareGiHitShadingNormal(gTriangles, gMaterials, gSurfaceVertices, hit, geometric_normal);
            // Cosine-weighted sampling cancels the Lambert cosine and 1/pi in the sampling weight.
            const float distance = max(dot(position - ray.origin, ray.direction), 1e-4);
            const float log_footprint = getHitMaterialLogFootprint(distance, dot(geometric_normal, ray.direction), kDiffuseMaterialConeSpread);
            path.throughput *= getHitDiffuseReflectance(hit, ab, ac, log_footprint);
            float3 incoming = 0.0;
            if (dot(geometric_normal, gSunDirection) > 0.0 && (gSunShadows == 0 || gSunOccluded[index] == kSoftwareGiMiss))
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
                const SoftwareGiRay cached_ray = gRays[index];
                const SoftwareGiHit cached_hit = gHits[index];
                float3 position, geometric_normal, ab, ac;
                getSoftwareGiHitSurface(gVertices, cached_hit, position, geometric_normal, ab, ac);
                const float log_footprint = getHitMaterialLogFootprint(cached.w, dot(geometric_normal, cached_ray.direction), material_cone_spread);
                signal.rgb += gSpecularWeights[index].rgb * getHitDiffuseReflectance(cached_hit, ab, ac, log_footprint) * cached.rgb;
            }
            signal.w += track_hit_distance ? cached.w : 0.0;
            continue;
        }
#endif
#ifndef SOFTWARE_GI_SPECULAR
        if (gUseScreenHits != 0)
        {
            const SoftwareGiScreenHit screen_hit = gScreenHits[index];
            if (screen_hit.pixel != kSoftwareGiMiss)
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
        const SoftwareGiRay ray = gRays[index];
        const SoftwareGiHit hit = gHits[index];
#ifdef SOFTWARE_GI_SPECULAR
        // A rejected GGX direction has no sample, while an environment hit is effectively at infinity.
        float hit_distance = ray.max_t > 0.0 ? 65504.0 : 0.0;
#else
        float hit_distance = reblur ? 1.0 : ray.max_t;
#endif
        if (ray.max_t > 0.0 && hit.instance != kSoftwareGiMiss)
        {
            float3 position, geometric_normal, ab, ac;
            getSoftwareGiHitSurface(gVertices, hit, position, geometric_normal, ab, ac);
            const float distance = max(dot(position - ray.origin, ray.direction), 1e-4);
#ifdef SOFTWARE_GI_SPECULAR
            hit_distance = distance;
#endif
            if (dot(geometric_normal, ray.direction) < 0.0)
            {
                const float3 normal = getSoftwareGiHitShadingNormal(gTriangles, gMaterials, gSurfaceVertices, hit, geometric_normal);
                float3 incoming = evaluateHitIrradiance(index, position, normal, geometric_normal) / kPi;
#ifdef SOFTWARE_GI_ACCUMULATED_BOUNCES
                incoming += gBouncePaths[index].radiance;
#endif
                if (gSkyIntensity > 0.0)
                {
                    incoming += gSkyIntensity * gSkyIrradiance[index].rgb;
                }
                const float log_footprint = getHitMaterialLogFootprint(distance, dot(geometric_normal, ray.direction), material_cone_spread);
                const float3 reflected = any(incoming > 0.0) ? getHitDiffuseReflectance(hit, ab, ac, log_footprint) * incoming : 0.0;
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
#else
[numthreads(32, 1, 1)]
void computeShader(uint3 id : SV_DispatchThreadID)
{
    const uint probe_count = kSoftwareGiGridSize * kSoftwareGiGridSize * kSoftwareGiGridSize;
    if (id.x >= probe_count)
    {
        return;
    }

    SoftwareGiProbe probe = (SoftwareGiProbe)0;
    float weights[6] = (float[6])0;
    uint front_hits = 0;
    uint back_hits = 0;
    for (uint sample_index = 0; sample_index < gRaysPerProbe; ++sample_index)
    {
        const uint index = id.x * gRaysPerProbe + sample_index;
        const SoftwareGiRay ray = gRays[index];
        const SoftwareGiHit hit = gHits[index];
        float distance = ray.max_t;
        float3 radiance = 0.0;
        if (hit.instance != kSoftwareGiMiss)
        {
            float3 position, normal, ab, ac;
            getSoftwareGiHitSurface(gVertices, hit, position, normal, ab, ac);
            distance = length(position - ray.origin);
            const bool front_face = dot(normal, ray.direction) < 0.0;
            front_hits += front_face ? 1 : 0;
            back_hits += front_face ? 0 : 1;
            if (front_face)
            {
                const float3 irradiance = evaluateHitIrradiance(index, position, normal, normal);
                const float log_footprint = getHitMaterialLogFootprint(distance, dot(normal, ray.direction), kDiffuseMaterialConeSpread);
                radiance = any(irradiance > 0.0) ? getHitDiffuseReflectance(hit, ab, ac, log_footprint) * (irradiance / kPi) : 0.0;
            }
        }
        const float3 weight = abs(ray.direction);
        const uint3 lobe = getSoftwareGiLobes(ray.direction);
        [unroll]
        for (uint axis = 0; axis < 3; ++axis)
        {
            probe.irradiance[lobe[axis]].rgb += radiance * weight[axis];
            probe.distance_moments[lobe[axis]] += float2(distance, distance * distance) * weight[axis];
            weights[lobe[axis]] += weight[axis];
        }
    }
    // A probe enclosed by a solid sees mostly back faces and must not contribute to nearby receivers.
    const float valid = back_hits <= max(front_hits, gRaysPerProbe / 4) ? 1.0 : 0.0;
    [unroll]
    for (uint lobe = 0; lobe < 6; ++lobe)
    {
        const float inverse_weight = rcp(max(weights[lobe], 1e-4));
        probe.irradiance[lobe] = float4(probe.irradiance[lobe].rgb * inverse_weight, valid);
        probe.distance_moments[lobe] *= inverse_weight;
    }
    gProbes[id.x] = probe;
}
#endif
#endif
