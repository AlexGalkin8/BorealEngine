#include "lighting/indirect/raytraced_gi.hlsli"
#include "common/shader_constants.hlsli"

StructuredBuffer<RayTracingRay> gRays : register(t0);
StructuredBuffer<RayTracingHit> gHits : register(t1);
StructuredBuffer<float3> gVertices : register(t2);

#if defined(SOFTWARE_GI_BOUNCE_RAYS)
StructuredBuffer<RaySurfaceTriangle> gTriangles : register(t3);
#ifdef SOFTWARE_GI_BRDF_BOUNCES
#include "raytracing/ray_material.hlsli"
#include "lighting/indirect/brdf_bounce.hlsli"
#ifdef SOFTWARE_GI_SPECULAR
StructuredBuffer<float4> gSpecularWeights : register(t4);
#endif
RWStructuredBuffer<SoftwareGiBouncePath> gBouncePaths : register(u1);
#else
StructuredBuffer<RaySurfaceMaterial> gMaterials : register(t4);
StructuredBuffer<RaySurfaceVertex> gSurfaceVertices : register(t5);
#endif
RWStructuredBuffer<RayTracingRay> gBounceRays : register(u0);
#if defined(SOFTWARE_GI_BRDF_CACHE) && defined(SOFTWARE_GI_SPECULAR)
StructuredBuffer<float4> gCachedHitLighting : register(t5);
#elif defined(SOFTWARE_GI_HIT_LIGHTING_CACHE) || defined(SOFTWARE_GI_BRDF_CACHE)
#include "lighting/indirect/hit_lighting_cache.hlsli"
#ifdef SOFTWARE_GI_BRDF_CACHE
RWBuffer<uint> gHitCacheOwners : register(u2);
RWStructuredBuffer<uint> gSampleData : register(u3);
#else
RWBuffer<uint> gHitCacheOwners : register(u0, space3);
#endif
#include "lighting/indirect/bounce_sharing.hlsli"
#endif
#elif defined(SOFTWARE_GI_SHADOW_RAYS)
RWStructuredBuffer<RayTracingRay> gShadowRays : register(u0);
#endif

#ifdef SOFTWARE_GI_BOUNCE_RAYS
#include "shared/pixel_gi.hlsli"
ConstantBuffer<BounceRayConstants> gHit : register(b0);
#else
#include "lighting/indirect/ray_lighting_constants.hlsli"
#endif

#if defined(SOFTWARE_GI_BOUNCE_RAYS)
[numthreads(64, 1, 1)]
void computeShader(uint3 id : SV_DispatchThreadID)
{
    const uint index = id.x;
    if (index >= gHit.ray_count)
    {
        return;
    }
    const RayTracingRay incoming = gRays[index];
    const RayTracingHit hit = gHits[index];
    RayTracingRay ray = { float3(0.0, 0.0, 0.0), 0.0, float3(0.0, 1.0, 0.0), 0.0 };
#ifdef SOFTWARE_GI_BRDF_BOUNCES
    SoftwareGiBouncePath path = { float3(1.0, 1.0, 1.0), float3(0.0, 0.0, 0.0) };
#endif
    float max_distance = incoming.max_t;
#if defined(SOFTWARE_GI_BRDF_CACHE) && defined(SOFTWARE_GI_SPECULAR)
    // The hit cache masks primary shadow queries. A private GGX continuation still needs the original reach.
    const float4 cached = gCachedHitLighting[index];
    if (cached.w > 0.0) max_distance = gHit.trace_distance;
#elif defined(SOFTWARE_GI_BRDF_CACHE)
    uint sample_data = 0u;
#endif
    if (max_distance > 0.0 && hit.instance != kRayTracingMiss)
    {
        float3 position, geometric_normal, ab, ac;
        getRayHitSurface(gVertices, hit, position, geometric_normal, ab, ac);
        if (dot(geometric_normal, incoming.direction) < 0.0 && !isUnlitHit(gTriangles, gMaterials, hit))
        {
#ifdef SOFTWARE_GI_HIT_LIGHTING_CACHE
            const uint4 key = getHitLightingCacheKey(hit, position);
            const uint cell_hash = getHitLightingCacheIndex(key, 0xffffffffu);
            uint unused_probe;
            const uint owner = claimDiffuseSample(index, hit, position, geometric_normal, cell_hash, gHit.hit_cache_mask, unused_probe);
            if (owner != 0 && owner != index + 1u)
            {
                gBounceRays[index] = ray;
                return;
            }
#endif
            // Use a separate sequence at each depth, indexed by the absolute sample number.
            const uint pixel_index = index % gHit.pixel_count;
            const uint sample_index = gHit.sample_offset + index / gHit.pixel_count;
            float2 xi = bounceSample(pixel_index, sample_index, gHit.bounce_index);
#ifdef SOFTWARE_GI_HIT_LIGHTING_CACHE
            if (owner == index + 1u)
            {
                xi = cellSample(key.xyz, key.w, sample_index);
            }
#endif
#ifdef SOFTWARE_GI_BRDF_BOUNCES
#ifdef SOFTWARE_GI_SPECULAR
            const float roughness = gSpecularWeights[index].w;
            const float spread = max(gHit.pixel_cone_spread, kDiffuseMaterialConeSpread * roughness * roughness);
#else
            const float spread = max(gHit.pixel_cone_spread, kDiffuseMaterialConeSpread);
#endif
            const float distance = max(dot(position - incoming.origin, incoming.direction), 1e-4);
            const float footprint = getHitMaterialLogFootprint(distance, dot(geometric_normal, incoming.direction), spread);
            float3 normal;
            const HitMaterial material = loadHitMaterial(gTriangles, hit, position, ab, ac, footprint, geometric_normal, true, normal);
            ray.origin = position + geometric_normal * kRayOriginBias;
            ray.min_t = kRayOriginBias;
            const float3 view = -incoming.direction;
            const float3 shading = correctSpecularNormal(normal, geometric_normal, view);
            const float probability = brdfSpecularProbability(material, clamp(dot(shading, view), kMinSpecularNdotV, 1.0));
            float2 cosine_sample = float2((xi.x - probability) / max(1.0 - probability, 1e-6), xi.y);
            float3 proposal = shading;
            bool trace = true;
            bool defer_weight = false;
#ifdef SOFTWARE_GI_BRDF_CACHE
            // Sample the cosine lobe about the triangle normal so every receiver can reconstruct the same world direction.
            // Use that same proposal in the mixture PDF, even when this ray chooses GGX.
            proposal = geometric_normal;
            if (xi.x >= probability)
            {
#ifdef SOFTWARE_GI_SPECULAR
                if (cached.w > 0.0)
                {
                    const uint code = (uint(cached.w) - 1u) >> 2u;
                    if (code != 0)
                    {
                        cosine_sample = decodeCosineSample(code);
                        trace = false;
                    }
                }
#else
                uint probe = 0;
                uint owner = 0;
                if (gHit.share_paths != 0)
                {
                    const uint4 key = getHitLightingCacheKey(hit, position);
                    const uint hash = getHitLightingCacheIndex(key, 0xffffffffu);
                    owner = claimDiffuseSample(index, hit, position, geometric_normal, hash, gHit.hit_cache_mask, probe);
                    trace = owner == 0 || owner == index + 1u;
                    cosine_sample = cellSample(key.xyz, key.w, sample_index);
                }
                const uint code = encodeCosineSample(cosine_sample);
                sample_data = trace ? packBrdfSample(code, probe) : kBrdfFollowerBit | (owner - 1u);
                cosine_sample = decodeCosineSample(code);
                defer_weight = true;
#endif
            }
#endif
            ray.direction = sampleBrdfDirection(view, shading, proposal, material.roughness, xi, probability, cosine_sample);
            if (!defer_weight)
                path.throughput *= brdfSampleWeight(material, view, shading, geometric_normal, proposal, ray.direction, probability);
#if defined(SOFTWARE_GI_BRDF_CACHE) && defined(SOFTWARE_GI_SPECULAR)
            if (!trace) path.radiance = path.throughput * cached.rgb;
#endif
            ray.max_t = trace && any(path.throughput > 0.0) ? max_distance : 0.0;
#else
            const float3 normal = getRayHitShadingNormal(gTriangles, gMaterials, gSurfaceVertices, hit, geometric_normal);
            ray = generateDiffuseRay(position + geometric_normal * kRayOriginBias, normal, geometric_normal,
                xi, kRayOriginBias, incoming.max_t);
#endif
        }
    }
#ifdef SOFTWARE_GI_BRDF_BOUNCES
#if defined(SOFTWARE_GI_BRDF_CACHE) && !defined(SOFTWARE_GI_SPECULAR)
    gSampleData[index] = sample_data;
#endif
    // Initialize even terminated paths. The primary shader reads every slot in the batch.
    gBouncePaths[index] = path;
#endif
    gBounceRays[index] = ray;
}
#elif defined(SOFTWARE_GI_SHADOW_RAYS)
[numthreads(64, 1, 1)]
void computeShader(uint3 id : SV_DispatchThreadID)
{
    const uint index = id.x;
    if (index >= gHit.ray_count)
    {
        return;
    }
    const RayTracingHit hit = gHits[index];
    RayTracingRay shadow = { float3(0.0, 0.0, 0.0), 0.0, float3(0.0, 1.0, 0.0), 0.0 };
    if (gRays[index].max_t > 0.0 && hit.instance != kRayTracingMiss)
    {
        float3 position, normal;
        getRayHitSurface(gVertices, hit, position, normal);
        if (dot(normal, gRays[index].direction) < 0.0)
        {
            shadow.origin = position + normal * kRayOriginBias;
            if (gHit.trace_sun != 0)
            {
                if (dot(normal, gHit.lights.sun_direction) > 0.0)
                {
                    // The BVH bounds diagonal covers all possible blockers from a hit inside the scene.
                    shadow.min_t = kRayOriginBias;
                    shadow.direction = gHit.lights.sun_direction;
                    shadow.max_t = gHit.lights.sun_trace_distance;
                }
            }
            else
            {
                const float3 to_light = gHit.lights.point_position - shadow.origin;
                if (canTracePointShadow(to_light, normal, gHit.lights.point_radius))
                {
                    const float distance = length(to_light);
                    shadow.min_t = kRayOriginBias;
                    shadow.direction = to_light / distance;
                    shadow.max_t = distance - kRayOriginBias;
                }
            }
        }
    }
    gShadowRays[index] = shadow;
}
#endif
