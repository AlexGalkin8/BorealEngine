#include "gi/software_gi_common.hlsli"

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
    if (compact_index == kSoftwareGiMiss)
    {
        if (gClosestHit != 0)
        {
            gHits.Store4(index * 16, uint4(0, 0, kSoftwareGiMiss, kSoftwareGiMiss));
        }
        else
        {
            gHits.Store(index * 4, kSoftwareGiMiss);
        }
        return;
    }
    if (gClosestHit != 0)
    {
        gHits.Store4(index * 16, gCompactHits.Load4(compact_index * 16));
    }
    else
    {
        gHits.Store(index * 4, gCompactHits.Load(compact_index * 4));
    }
}
#else
StructuredBuffer<SoftwareGiRay> gRays : register(t0);
RWStructuredBuffer<SoftwareGiRay> gCompactRays : register(u0);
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
    const SoftwareGiRay ray = gRays[index];
    const bool active = ray.max_t > 0.0;
    const uint wave_count = WaveActiveCountBits(active);
    const uint local_index = WavePrefixCountBits(active);
    uint wave_offset = 0;
    if (WaveIsFirstLane() && wave_count != 0)
    {
        InterlockedAdd(gActiveCount[0], wave_count, wave_offset);
    }
    wave_offset = WaveReadLaneFirst(wave_offset);
    const uint compact_index = active ? wave_offset + local_index : kSoftwareGiMiss;
    gCompactIndices[index] = compact_index;
    if (active)
    {
        gCompactRays[compact_index] = ray;
    }
}
#endif
