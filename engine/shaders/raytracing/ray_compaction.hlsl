#include "raytracing/raytracing.hlsli"

cbuffer RayCompactionConstants : register(b0)
{
    uint gRayCount;
    uint gClosestHit;
}

#ifdef RAY_COMPACT_SCATTER
StructuredBuffer<uint> gCompactIndices : register(t0);
ByteAddressBuffer gCompactHits : register(t1);
RWByteAddressBuffer gHits : register(u0);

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
        if (gClosestHit != 0)
        {
            gHits.Store4(index * kRayHitStride, uint4(0, 0, kRayTracingMiss, kRayTracingMiss));
        }
        else
        {
            gHits.Store(index * kRayAnyHitStride, kRayTracingMiss);
        }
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
RWStructuredBuffer<RayTracingRay> gCompactRays : register(u0);
RWStructuredBuffer<uint> gCompactIndices : register(u1);
RWStructuredBuffer<uint> gActiveCount : register(u2);

[numthreads(128, 1, 1)]
void computeShader(uint3 id : SV_DispatchThreadID)
{
    const uint index = id.x;
    if (gRayCount == 0)
    {
        if (index == 0)
        {
            gActiveCount[0] = 0;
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
    gCompactIndices[index] = compact_index;
    if (active)
    {
        gCompactRays[compact_index] = ray;
    }
}
#endif
