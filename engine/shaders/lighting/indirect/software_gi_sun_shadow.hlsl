#include "lighting/indirect/raytraced_gi.hlsli"

#ifdef SOFTWARE_GI_MERGE_SUN_SHADOW

StructuredBuffer<uint> gCsmResults : register(t0);
RWStructuredBuffer<uint> gSunHits : register(u0);

cbuffer SunShadowMerge : register(b0)
{
    uint gRayCount;
}

[numthreads(64, 1, 1)]
void computeShader(uint index : SV_DispatchThreadID)
{
    if (index >= gRayCount)
        return;

    if (gCsmResults[index] == 0)
        gSunHits[index] = 0;
}

#else

#include "lighting/shadows/directional_shadow_sampling.hlsli"
#include "lighting/shadows/csm_receiver_tiles.hlsli"

StructuredBuffer<RayTracingRay> gRays : register(t0);
StructuredBuffer<RayTracingHit> gHits : register(t1);
StructuredBuffer<float3> gVertices : register(t2);
Texture2D<float> gShadowDepth : register(t3);
Buffer<uint> gReceiverRows : register(t4);
RWStructuredBuffer<RayTracingRay> gShadowRays : register(u0);
RWStructuredBuffer<uint> gCsmResults : register(u1);

cbuffer SunShadow : register(b0)
{
    float3 gSunDirection;
    uint gRayCount;
    float gSunTraceDistance;
    uint gDepthCoverageMask;
    uint2 gPadding;
    DirectionalShadowSamplingConstants gDirectionalShadow;
}

bool hasReceiverCoverage(uint cascade, int2 first_texel, int2 last_texel, float2 tile_size)
{
    const uint2 first = getReceiverTile((float2(first_texel) + 0.5) / tile_size);
    const uint2 last = getReceiverTile((float2(last_texel) + 0.5) / tile_size);
    const uint columns = makeReceiverColumnMask(first.x, last.x);
    for (uint row = first.y; row <= last.y; ++row)
    {
        if ((gReceiverRows[getReceiverRowIndex(cascade, row)] & columns) != columns)
            return false;
    }
    return true;
}

uint sampleSunAtHit(float3 position, float3 geometric_normal)
{
    const float3 receiver = position + geometric_normal * gDirectionalShadow.depth_biases_and_normal_bias.w;
    uint atlas_width, atlas_height;
    gShadowDepth.GetDimensions(atlas_width, atlas_height);
    const uint2 tile_size = uint2(atlas_width, atlas_height) / 2;

    // Secondary hits may be outside the view frustum. Choose the most detailed covered light-space tile.
    [loop]
    for (uint cascade = 0; cascade < kCascadeCount; ++cascade)
    {
        if ((gDepthCoverageMask & (1u << cascade)) == 0)
            continue;

        const float3 ndc = projectDirectionalShadowReceiver(gDirectionalShadow, receiver, cascade);
        if (ndc.z <= 0.0 || ndc.z >= 1.0)
            continue;
        const float2 uv = ndcToUv(ndc.xy);
        const int2 first = int2(floor(uv * tile_size - 0.5));
        const int2 last = first + 1;
        if (any(first < 0) || any(last >= int2(tile_size)) || !hasReceiverCoverage(cascade, first, last, tile_size))
            continue;

        const int2 origin = int2(cascade % 2, cascade / 2) * int2(tile_size) + first;
        const float comparison_depth = ndc.z - gDirectionalShadow.depth_biases_and_normal_bias[cascade];
        uint occluded = 0;
        [unroll]
        for (uint y = 0; y < 2; ++y)
        {
            [unroll]
            for (uint x = 0; x < 2; ++x)
            {
                occluded += gShadowDepth.Load(int3(origin + int2(x, y), 0)) < comparison_depth ? 1u : 0u;
            }
        }
        // The raster shadow map can omit backfaces which are treated as blockers by the ray scene.
        // Trust a covered, fully occluded footprint; trace clear or mixed results to avoid light leaks.
        if (occluded == 4)
            return 0;
        return kSoftwareGiCsmFallback;
    }
    return kSoftwareGiCsmFallback;
}

[numthreads(64, 1, 1)]
void computeShader(uint index : SV_DispatchThreadID)
{
    if (index >= gRayCount)
        return;

    RayTracingRay shadow = { float3(0.0, 0.0, 0.0), 0.0, float3(0.0, 1.0, 0.0), 0.0 };
    uint result = kSoftwareGiCsmUnused;
    const RayTracingRay incoming = gRays[index];
    const RayTracingHit hit = gHits[index];
    if (incoming.max_t > 0.0 && hit.instance != kRayTracingMiss)
    {
        float3 position, normal;
        getRayHitSurface(gVertices, hit, position, normal);
        if (dot(normal, incoming.direction) < 0.0 && dot(normal, gSunDirection) > 0.0)
        {
            result = sampleSunAtHit(position, normal);
            if (result == kSoftwareGiCsmFallback)
            {
                shadow.origin = position + normal * kRayOriginBias;
                shadow.direction = gSunDirection;
                shadow.min_t = kRayOriginBias;
                shadow.max_t = gSunTraceDistance;
            }
        }
    }
    gShadowRays[index] = shadow;
    gCsmResults[index] = result;
}

#endif
