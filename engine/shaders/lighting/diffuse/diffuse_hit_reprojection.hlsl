#include "shared/diffuse.hlsli"
#include "lighting/indirect/raytraced_gi.hlsli"
#include "common/normal_encoding.hlsli"
#include "common/screenspace/screen_space_trace.hlsli"

Texture2D<float> gDepth : register(t0);
Texture2D<float4> gGeometricNormal : register(t1);
StructuredBuffer<RayTracingHit> gWorldHits : register(t2);
StructuredBuffer<float3> gVertices : register(t3);
RWStructuredBuffer<RayTracingRay> gRays : register(u0);
RWStructuredBuffer<SoftwareGiScreenHit> gScreenHits : register(u1);

ConstantBuffer<DiffuseScreenTraceConstants> gTrace : register(b0);

[numthreads(64, 1, 1)]
void computeShader(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gTrace.ray_count) return;
    RayTracingRay ray = gRays[id.x];
    const RayTracingHit hit = gWorldHits[id.x];
    float3 position, normal;
    if (!getFrontFacingHitSurface(gVertices, ray, hit, position, normal))
    {
        return;
    }
    uint2 full_size;
    gDepth.GetDimensions(full_size.x, full_size.y);
    const ScreenSpaceTraceView view = { gTrace.view_projection, float2(full_size), gTrace.near_plane, gTrace.far_plane };
    ScreenSpaceProbe probe;
    if (!sampleScreenSpaceDepth(gDepth, view, position, probe) || !probe.has_surface) return;
    if (screenEdgeDistance(probe.uv) < 0.02 || abs(probe.depth_delta) > 0.02) return;
    const uint2 pixel = uint2(probe.uv * full_size);
    const uint index = (gTrace.first_ray + id.x) % (gTrace.width * gTrace.height);
    const uint2 receiver = getTraceReceiverPixel(uint2(index % gTrace.width, index / gTrace.width), uint2(gTrace.width, gTrace.height), full_size);
    if (all(pixel == receiver)) return;
    const float4 surface = gGeometricNormal.Load(int3(pixel, 0));
    // Preserve the confirmed BVH hit when the screen source cannot reproduce its BRDF.
    if (surface.w != 0.0) return;
    const float3 visible_normal = decodeOctahedralNormal(surface.xy);
    if (dot(visible_normal, normal) < 0.98) return;
    const float distance = dot(position - ray.origin, ray.direction);
    if (distance <= 0.0 || distance > ray.max_t) return;
    // Closest-hit already established visibility along this ray. The depth and normal tests identify its screen-space surface.
    const SoftwareGiScreenHit result = { pixel.y * full_size.x + pixel.x, distance };
    gScreenHits[id.x] = result;
    ray.max_t = 0.0;
    gRays[id.x] = ray;
}
