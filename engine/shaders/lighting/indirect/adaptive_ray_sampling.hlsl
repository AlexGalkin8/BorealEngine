#include "shared/diffuse.hlsli"
#include "lighting/indirect/raytraced_gi.hlsli"
#include "geometry/gbuffer.hlsli"
#include "common/space_transform.hlsli"

ConstantBuffer<AdaptiveRayConstants> gAdaptive : register(b0);

#if defined(ADAPTIVE_CLASSIFY)
Texture2D<float> gDepth : register(t0);
Texture2D<float4> gNormal : register(t1);
Texture2D<float2> gGeometricNormal : register(t2);
#ifdef ADAPTIVE_SPECULAR
Texture2D<float4> gBaseColor : register(t3);
Texture2D<float2> gMaterial : register(t4);
Texture2D<float4> gEmissive : register(t5);
Texture2D<float4> gSpecular : register(t6);
Texture2D<float4> gSsrHits : register(t7);
#endif
RWStructuredBuffer<uint> gRepresentative : register(u0);

bool compatibleSurface(uint2 a, uint2 b, uint2 full_size, bool coarse)
{
    const int3 ta = int3(getTraceReceiverPixel(a, uint2(gAdaptive.width, gAdaptive.height), full_size), 0);
    const int3 tb = int3(getTraceReceiverPixel(b, uint2(gAdaptive.width, gAdaptive.height), full_size), 0);
    const float da = gDepth.Load(ta);
    const float db = gDepth.Load(tb);
    const float3 na = gNormal.Load(ta).xyz;
    const float3 nb = gNormal.Load(tb).xyz;
    if (da >= 1.0 || db >= 1.0 || dot(na, na) <= 1e-6 || dot(nb, nb) <= 1e-6)
    {
        return false;
    }
    const float za = linearizeDepth(da, gAdaptive.near_plane, gAdaptive.far_plane);
    const float zb = linearizeDepth(db, gAdaptive.near_plane, gAdaptive.far_plane);
    const float depth_tolerance = coarse ? max(0.015, min(za, zb) * 0.01) : max(0.02, min(za, zb) * 0.015);
    if (abs(za - zb) > depth_tolerance || dot(normalize(na), normalize(nb)) < (coarse ? 0.99 : 0.98) ||
        dot(decodeOctahedralNormal(gGeometricNormal.Load(ta)), decodeOctahedralNormal(gGeometricNormal.Load(tb))) < (coarse ? 0.995 : 0.99))
    {
        return false;
    }
#ifdef ADAPTIVE_SPECULAR
    const float2 ma = gMaterial.Load(ta);
    const float2 mb = gMaterial.Load(tb);
    const float4 ca = gBaseColor.Load(ta);
    const float4 cb = gBaseColor.Load(tb);
    const float ao_a = gEmissive.Load(ta).a;
    const float ao_b = gEmissive.Load(tb).a;
    // Narrow reflection lobes and mixed SSR/world-space contributions need individual samples.
    const float tolerance = coarse ? 0.03 : 0.05;
    if (min(ma.x, mb.x) < (coarse ? 0.7 : 0.45) || any(abs(ma - mb) > tolerance) || ca.a <= 0.0 || cb.a <= 0.0 ||
        any(abs(ca - cb) > tolerance) || isGBufferUnlit(min(ao_a, ao_b)) || abs(ao_a - ao_b) > tolerance ||
        any(abs(gSpecular.Load(ta) - gSpecular.Load(tb)) > tolerance) ||
        (gAdaptive.use_ssr != 0 && max(gSsrHits.Load(ta).a, gSsrHits.Load(tb).a) > 0.001))
    {
        return false;
    }
#endif
    return true;
}

void classifyQuad(uint2 block, uint2 full_size)
{
    const uint2 origin = block * 2;
    if (any(origin >= uint2(gAdaptive.width, gAdaptive.height))) return;
    // Rotate the representative over frames, while preserving every pixel in a discontinuity block.
    const uint phase = (gAdaptive.phase + (block.x ^ block.y)) & 3u;
    const uint2 representative = origin + uint2(phase & 1u, phase >> 1);
    bool coherent = all(origin + 1 < uint2(gAdaptive.width, gAdaptive.height));
    if (coherent)
    {
        [unroll]
        for (uint i = 0; i < 4; ++i)
        {
            coherent = coherent && compatibleSurface(representative, origin + uint2(i & 1u, i >> 1), full_size, false);
        }
    }
    const uint representative_index = representative.y * gAdaptive.width + representative.x;
    [unroll]
    for (uint i = 0; i < 4; ++i)
    {
        const uint2 pixel = origin + uint2(i & 1u, i >> 1);
        if (all(pixel < uint2(gAdaptive.width, gAdaptive.height)))
        {
            const uint index = pixel.y * gAdaptive.width + pixel.x;
            gRepresentative[index] = coherent ? representative_index : index;
        }
    }
}

#ifdef ADAPTIVE_LARGE_BLOCKS
bool tryClassifyLargeBlock(uint2 block, uint2 full_size)
{
    const uint2 origin = block * 4;
    if (any(origin + 3 >= uint2(gAdaptive.width, gAdaptive.height))) return false;
    const uint phase = (gAdaptive.phase + (block.x ^ block.y)) & 15u;
    const uint2 representative = origin + uint2(phase & 3u, phase >> 2);
    // Compare every receiver to the same representative to limit accumulated surface variation.
    [loop]
    for (uint i = 0; i < 16; ++i)
    {
        if (!compatibleSurface(representative, origin + uint2(i & 3u, i >> 2), full_size, true)) return false;
    }

    const uint representative_index = representative.y * gAdaptive.width + representative.x;
    [unroll]
    for (uint i = 0; i < 16; ++i)
    {
        const uint2 pixel = origin + uint2(i & 3u, i >> 2);
        gRepresentative[pixel.y * gAdaptive.width + pixel.x] = representative_index;
    }
    return true;
}
#endif

[numthreads(8, 8, 1)]
void computeShader(uint2 block : SV_DispatchThreadID)
{
    uint2 full_size;
    gDepth.GetDimensions(full_size.x, full_size.y);
#ifdef ADAPTIVE_LARGE_BLOCKS
    if (any(block * 4 >= uint2(gAdaptive.width, gAdaptive.height)) || tryClassifyLargeBlock(block, full_size)) return;

    // Split a discontinuous or partial 4x4 block into the existing 2x2 classifier.
    [unroll]
    for (uint i = 0; i < 4; ++i)
    {
        classifyQuad(block * 2 + uint2(i & 1u, i >> 1), full_size);
    }
#else
    classifyQuad(block, full_size);
#endif
}
#else
StructuredBuffer<uint> gRepresentative : register(t0);
#ifdef ADAPTIVE_MASK_RAYS
RWStructuredBuffer<RayTracingRay> gRays : register(u0);
[numthreads(64, 1, 1)]
void computeShader(uint3 id : SV_DispatchThreadID)
{
    const uint pixel_count = gAdaptive.width * gAdaptive.height;
    const uint pixel_index = id.x;
    if (pixel_index >= pixel_count) return;
    if (gRepresentative[pixel_index] != pixel_index)
    {
        // Unused slots follow the same Radeon Rays contract as background pixels.
        for (uint index = pixel_index; index < gAdaptive.ray_count; index += pixel_count)
        {
            gRays[index].min_t = 0.0;
            gRays[index].max_t = 0.0;
        }
    }
}
#else
RWStructuredBuffer<float4> gRadiance : register(u0);
[numthreads(64, 1, 1)]
void computeShader(uint3 id : SV_DispatchThreadID)
{
    const uint index = id.x;
    if (index >= gAdaptive.width * gAdaptive.height) return;
    const uint representative = gRepresentative[index];
    // A representative is never overwritten by this dispatch.
    if (representative != index) gRadiance[index] = gRadiance[representative];
}
#endif
#endif
