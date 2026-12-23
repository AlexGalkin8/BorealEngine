#include "lighting/indirect/raytraced_gi.hlsli"
#include "common/shader_constants.hlsli"

StructuredBuffer<RayTracingRay> gRays : register(t0);
StructuredBuffer<RayTracingHit> gHits : register(t1);
StructuredBuffer<float3> gVertices : register(t2);

#if defined(SOFTWARE_GI_BOUNCE_RAYS)
StructuredBuffer<RaySurfaceTriangle> gTriangles : register(t3);
StructuredBuffer<RaySurfaceMaterial> gMaterials : register(t4);
StructuredBuffer<RaySurfaceVertex> gSurfaceVertices : register(t5);
RWStructuredBuffer<RayTracingRay> gBounceRays : register(u0);
#elif defined(SOFTWARE_GI_SHADOW_RAYS)
RWStructuredBuffer<RayTracingRay> gShadowRays : register(u0);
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
#include "lighting/indirect/ray_lighting_constants.hlsli"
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
    const RayTracingRay incoming = gRays[index];
    const RayTracingHit hit = gHits[index];
    RayTracingRay ray = { float3(0.0, 0.0, 0.0), 0.0, float3(0.0, 1.0, 0.0), 0.0 };
    if (incoming.max_t > 0.0 && hit.instance != kRayTracingMiss)
    {
        float3 position, geometric_normal;
        getRayHitSurface(gVertices, hit, position, geometric_normal);
        if (dot(geometric_normal, incoming.direction) < 0.0)
        {
            // Use a separate sequence at each depth, indexed by the absolute sample number.
            const uint pixel_index = index % gPixelCount;
            const uint sample_index = gSampleOffset + index / gPixelCount;
            uint hash = (pixel_index * 747796405u) ^ (sample_index * 2891336453u + gBounceIndex * 277803737u);
            hash = (hash ^ (hash >> 16)) * 2246822519u;
            hash ^= hash >> 13;
            const float2 xi = (float2(hash & 65535u, hash >> 16) + 0.5) / 65536.0;
            const float3 normal = getRayHitShadingNormal(gTriangles, gMaterials, gSurfaceVertices, hit, geometric_normal);
            ray = generateDiffuseRay(position + geometric_normal * kRayOriginBias, normal, geometric_normal,
                xi, kRayOriginBias, incoming.max_t);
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
    const RayTracingHit hit = gHits[index];
    RayTracingRay shadow = { float3(0.0, 0.0, 0.0), 0.0, float3(0.0, 1.0, 0.0), 0.0 };
    if (gRays[index].max_t > 0.0 && hit.instance != kRayTracingMiss)
    {
        float3 position, normal;
        getRayHitSurface(gVertices, hit, position, normal);
        if (dot(normal, gRays[index].direction) < 0.0)
        {
            shadow.origin = position + normal * kRayOriginBias;
            if (gTraceSun != 0)
            {
                if (dot(normal, gSunDirection) > 0.0)
                {
                    // The BVH bounds diagonal covers all possible blockers from a hit inside the scene.
                    shadow.min_t = kRayOriginBias;
                    shadow.direction = gSunDirection;
                    shadow.max_t = gSunTraceDistance;
                }
            }
            else
            {
                const float3 to_light = gPointPosition - shadow.origin;
                const float distance = length(to_light);
                if (distance > 2.0 * kRayOriginBias && distance < gPointRadius && dot(normal, to_light) > 0.0)
                {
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
