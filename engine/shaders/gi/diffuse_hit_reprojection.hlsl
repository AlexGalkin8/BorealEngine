#include "gi/software_gi_common.hlsli"
#include "normal_encoding.hlsli"
#include "screen_space_trace.hlsli"

Texture2D<float> gDepth : register(t0);
Texture2D<float2> gGeometricNormal : register(t1);
StructuredBuffer<SoftwareGiHit> gWorldHits : register(t2);
StructuredBuffer<float3> gVertices : register(t3);
RWStructuredBuffer<SoftwareGiRay> gRays : register(u0);
RWStructuredBuffer<SoftwareGiScreenHit> gScreenHits : register(u1);

cbuffer ReprojectionConstants : register(b0)
{
    float4x4 gViewProjection;
    uint2 gTraceSize;
    uint gRayCount;
    uint gFirstRay;
    float gNear;
    float gFar;
}

[numthreads(64, 1, 1)]
void computeShader(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gRayCount) return;
    SoftwareGiRay ray = gRays[id.x];
    const SoftwareGiHit hit = gWorldHits[id.x];
    if (ray.max_t <= 0.0 || hit.instance == kSoftwareGiMiss) return;

    float3 position, normal;
    getSoftwareGiHitSurface(gVertices, hit, position, normal);
    if (dot(normal, ray.direction) >= 0.0) return;
    uint2 full_size;
    gDepth.GetDimensions(full_size.x, full_size.y);
    const ScreenSpaceTraceView view = { gViewProjection, float2(full_size), gNear, gFar };
    ScreenSpaceProbe probe;
    if (!sampleScreenSpaceDepth(gDepth, view, position, probe) || !probe.has_surface) return;
    const float2 edge = min(probe.uv, 1.0 - probe.uv);
    if (min(edge.x, edge.y) < 0.02 || abs(probe.depth_delta) > 0.02) return;
    const uint2 pixel = uint2(probe.uv * full_size);
    const uint index = (gFirstRay + id.x) % (gTraceSize.x * gTraceSize.y);
    const uint2 receiver = getTraceReceiverPixel(uint2(index % gTraceSize.x, index / gTraceSize.x), gTraceSize, full_size);
    if (all(pixel == receiver)) return;
    const float3 visible_normal = decodeOctahedralNormal(gGeometricNormal.Load(int3(pixel, 0)));
    if (dot(visible_normal, normal) < 0.98) return;
    const float distance = dot(position - ray.origin, ray.direction);
    if (distance <= 0.0 || distance > ray.max_t) return;
    // Closest-hit already established visibility along this ray. The depth and normal tests identify its screen-space surface.
    const SoftwareGiScreenHit result = { pixel.y * full_size.x + pixel.x, distance };
    gScreenHits[id.x] = result;
    ray.max_t = 0.0;
    gRays[id.x] = ray;
}
