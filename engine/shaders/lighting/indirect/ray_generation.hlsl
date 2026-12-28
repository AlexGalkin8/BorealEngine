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
StructuredBuffer<float4> gSpecularWeights : register(t4);
RWStructuredBuffer<SoftwareGiBouncePath> gBouncePaths : register(u1);
#else
StructuredBuffer<RaySurfaceMaterial> gMaterials : register(t4);
StructuredBuffer<RaySurfaceVertex> gSurfaceVertices : register(t5);
#endif
RWStructuredBuffer<RayTracingRay> gBounceRays : register(u0);
#if defined(SOFTWARE_GI_HIT_LIGHTING_CACHE) || defined(SOFTWARE_GI_BRDF_CACHE)
#include "lighting/indirect/hit_lighting_cache.hlsli"
#ifdef SOFTWARE_GI_BRDF_CACHE
#include "lighting/diffuse/sky_bounce_cache.hlsli"
StructuredBuffer<float4> gCachedHitLighting : register(t5);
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
    if (gHit.bounce_index > 1) path = gBouncePaths[index];
#endif
    float max_distance = incoming.max_t;
#ifdef SOFTWARE_GI_BRDF_CACHE
    // The hit cache masks primary shadow queries. A private GGX continuation still needs the original reach.
    const float4 cached = gHit.specular_primary != 0 ? gCachedHitLighting[index] : 0.0;
    if (cached.w > 0.0) max_distance = gHit.trace_distance;
    uint sample_data = gHit.cached_sky != 0 ? index : 0u;
#endif
    if (max_distance > 0.0 && hit.instance != kRayTracingMiss)
    {
        float3 position, geometric_normal, ab, ac;
        getRayHitSurface(gVertices, hit, position, geometric_normal, ab, ac);
        if (dot(geometric_normal, incoming.direction) < 0.0 && !isUnlitHit(gTriangles, gMaterials, hit))
        {
#ifdef SOFTWARE_GI_HIT_LIGHTING_CACHE
            const uint cell_hash = getHitLightingCacheIndex(getHitLightingCacheKey(hit, position), 0xffffffffu);
            const uint owner = claimDiffuseSample(index, hit, position, geometric_normal, cell_hash);
            if (owner != 0 && owner != index + 1u)
            {
                gBounceRays[index] = ray;
                return;
            }
#endif
            // Use a separate sequence at each depth, indexed by the absolute sample number.
            const uint pixel_index = index % gHit.pixel_count;
            const uint sample_index = gHit.sample_offset + index / gHit.pixel_count;
            uint hash = (pixel_index * 747796405u) ^ (sample_index * 2891336453u + gHit.bounce_index * 277803737u);
            hash = (hash ^ (hash >> 16)) * 2246822519u;
            hash ^= hash >> 13;
            float2 xi = (float2(hash & 65535u, hash >> 16) + 0.5) / 65536.0;
#ifdef SOFTWARE_GI_HIT_LIGHTING_CACHE
            if (owner == index + 1u)
            {
                xi = cellSample(cell_hash, sample_index);
            }
#endif
#ifdef SOFTWARE_GI_BRDF_BOUNCES
            const float roughness = gHit.specular_primary != 0 ? gSpecularWeights[index].w : 1.0;
            const float spread = gHit.bounce_index == 1
                ? max(gHit.pixel_cone_spread, kDiffuseMaterialConeSpread * roughness * roughness) : kDiffuseMaterialConeSpread;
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
                if (gHit.cached_sky != 0)
                {
                    const SkyCacheKey key = makeSkyCacheKey(position, hit.primitive_index, index);
                    // Keep samples within the same batch independent, even when they hit the same cell.
                    const uint layer = index / gHit.pixel_count;
                    const uint hash = getSkyCacheSlot(key, 0xffffffffu) ^ (layer * 0x9e3779b9u);
                    sample_data = claimSkySample(index, hit, key, hash, layer * gHit.pixel_count, gHit.pixel_count);
                    trace = sample_data == index;
                    cosine_sample = cellSample(hash, sample_index);
                }
                else if (gHit.specular_primary == 0)
                {
                    const uint hash = getHitLightingCacheIndex(getHitLightingCacheKey(hit, position), 0xffffffffu);
                    if (gHit.share_paths != 0)
                    {
                        const uint owner = claimDiffuseSample(index, hit, position, geometric_normal, hash);
                        trace = owner == 0 || owner == index + 1u;
                        cosine_sample = cellSample(hash, sample_index);
                    }
                    sample_data = encodeCosineSample(cosine_sample);
                    cosine_sample = decodeCosineSample(sample_data);
                    defer_weight = true;
                }
                else if (cached.w > 0.0)
                {
                    const uint code = (uint(cached.w) - 1u) >> 2u;
                    if (code != 0)
                    {
                        cosine_sample = decodeCosineSample(code);
                        trace = false;
                    }
                }
            }
#endif
            ray.direction = sampleBrdfDirection(view, shading, proposal, material.roughness, xi, probability, cosine_sample);
            if (!defer_weight)
                path.throughput *= brdfSampleWeight(material, view, shading, geometric_normal, proposal, ray.direction, probability);
            bool needed = any(path.throughput > 0.0);
#ifdef SOFTWARE_GI_BRDF_CACHE
            if (!trace && cached.w > 0.0) path.radiance = path.throughput * cached.rgb;
            // A sky representative can have zero local weight while other views still need its visibility.
            needed = needed || (gHit.cached_sky != 0 && xi.x >= probability);
#endif
            ray.max_t = trace && needed ? max_distance : 0.0;
#else
            const float3 normal = getRayHitShadingNormal(gTriangles, gMaterials, gSurfaceVertices, hit, geometric_normal);
            ray = generateDiffuseRay(position + geometric_normal * kRayOriginBias, normal, geometric_normal,
                xi, kRayOriginBias, incoming.max_t);
#endif
        }
    }
#ifdef SOFTWARE_GI_BRDF_BOUNCES
#ifdef SOFTWARE_GI_BRDF_CACHE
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
