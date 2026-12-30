#include "raytracing/raytracing.hlsli"
#include "shared/ray_traversal.hlsli"

cbuffer RayCompactionConstants : register(b0)
{
    uint gRayCount;
    uint gClosestHit;
}

#if defined(RAY_COMPACT_SCATTER) || defined(RAY_COMPACT_INDICES)
RWByteAddressBuffer gHits : register(u0);

void writeInactiveHit(uint index)
{
    if (gClosestHit != 0)
    {
        gHits.Store4(index * kRayHitStride, uint4(0, 0, kRayTracingMiss, kRayTracingMiss));
    }
    else
    {
        gHits.Store(index * kRayAnyHitStride, kRayTracingMiss);
    }
}
#endif

#ifdef RAY_COMPACT_SCATTER
StructuredBuffer<uint> gCompactIndices : register(t0);
ByteAddressBuffer gCompactHits : register(t1);

[numthreads(128, 1, 1)]
void computeShader(uint3 id : SV_DispatchThreadID)
{
    const uint index = id.x;
    if (index >= gRayCount)
    {
        return;
    }
    const uint compact_index = gCompactIndices[index];
    if (compact_index == kRayTracingMiss)
    {
        writeInactiveHit(index);
        return;
    }
    if (gClosestHit != 0)
    {
        gHits.Store4(index * kRayHitStride, gCompactHits.Load4(compact_index * kRayHitStride));
    }
    else
    {
        gHits.Store(index * kRayAnyHitStride, gCompactHits.Load(compact_index * kRayAnyHitStride));
    }
}
#else
StructuredBuffer<RayTracingRay> gRays : register(t0);
#ifdef RAY_COMPACT_INDICES
// Traversal reads the dispatch arguments and the ray permutation from the same buffer.
RWStructuredBuffer<uint> gActiveCount : register(u1);
#else
RWStructuredBuffer<RayTracingRay> gCompactRays : register(u0);
RWStructuredBuffer<uint> gCompactIndices : register(u1);
RWStructuredBuffer<uint> gActiveCount : register(u2);
#endif

[numthreads(128, 1, 1)]
void computeShader(uint3 id : SV_DispatchThreadID)
{
    const uint index = id.x;
    if (gRayCount == 0)
    {
        if (index == 0)
        {
            gActiveCount[0] = 0;
#ifdef RAY_COMPACT_INDICES
            gActiveCount[kRayDispatchWord] = 0;
            gActiveCount[kRayDispatchWord + 1] = 1;
            gActiveCount[kRayDispatchWord + 2] = 1;
#endif
        }
        return;
    }
    if (index >= gRayCount)
    {
        return;
    }
    const RayTracingRay ray = gRays[index];
    const bool active = ray.max_t > 0.0;
    const uint wave_count = WaveActiveCountBits(active);
    const uint local_index = WavePrefixCountBits(active);
    uint wave_offset = 0;
    if (WaveIsFirstLane() && wave_count != 0)
    {
        InterlockedAdd(gActiveCount[0], wave_count, wave_offset);
    }
    wave_offset = WaveReadLaneFirst(wave_offset);
    const uint compact_index = active ? wave_offset + local_index : kRayTracingMiss;
#ifdef RAY_COMPACT_INDICES
    // Traversal writes only the active slots. Inactive slots may still hold results from the preceding batch.
    if (active)
    {
        gActiveCount[kRayIndexHeaderWords + compact_index] = index;
        // Count only the first batch of groups. Later indices reuse their stack slots.
        if (compact_index < kSharedWideStackSlots && compact_index % kWideTraceGroupSize == 0)
        {
            InterlockedAdd(gActiveCount[kRayDispatchWord], 1);
        }
    }
    else
    {
        writeInactiveHit(index);
    }
#else
    gCompactIndices[index] = compact_index;
    if (active)
    {
        gCompactRays[compact_index] = ray;
    }
#endif
}
#endif
