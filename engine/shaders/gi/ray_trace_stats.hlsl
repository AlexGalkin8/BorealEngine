#include "gi/software_gi_common.hlsli"

StructuredBuffer<SoftwareGiRay> gRays : register(t0);
ByteAddressBuffer gHits : register(t1);
StructuredBuffer<uint> gCompactIndices : register(t2);
StructuredBuffer<uint> gCsmResults : register(t3);
RWStructuredBuffer<uint4> gCounts : register(u0);

cbuffer RayTraceStats : register(b0)
{
    uint gRayCount;
    uint gStage;
    uint gClosestHit;
    uint gCacheUsed;
    uint gCsmUsed;
}

groupshared uint gValidInGroup;
groupshared uint gHitsInGroup;
groupshared uint gTracedInGroup;
groupshared uint gCsmInGroup;

[numthreads(256, 1, 1)]
void computeShader(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    if (gRayCount == 0)
    {
        if (lane < gStage)
        {
            gCounts[lane] = 0;
        }
        return;
    }

    if (lane == 0)
    {
        gValidInGroup = 0;
        gHitsInGroup = 0;
        gTracedInGroup = 0;
        gCsmInGroup = 0;
    }
    GroupMemoryBarrierWithGroupSync();

    uint valid = 0;
    uint hits = 0;
    uint traced = 0;
    uint csm = 0;
    [unroll]
    for (uint sample_index = 0; sample_index < 4; ++sample_index)
    {
        const uint index = group.x * 1024 + lane + sample_index * 256;
        if (index < gRayCount && gRays[index].max_t > 0.0)
        {
            // Full hits store the instance ID after two barycentric coordinates.
            const uint hit_offset = gClosestHit != 0 ? index * 16 + 8 : index * 4;
            ++valid;
            hits += gHits.Load(hit_offset) != kSoftwareGiMiss ? 1u : 0u;
            if (gCacheUsed == 0 || gCompactIndices[index] < 0x40000000u)
            {
                ++traced;
            }
        }
        if (gCsmUsed != 0 && index < gRayCount)
        {
            const uint result = gCsmResults[index];
            csm += result == 0 ? 1u : 0u;
        }
    }

    const uint wave_valid = WaveActiveSum(valid);
    const uint wave_hits = WaveActiveSum(hits);
    const uint wave_traced = WaveActiveSum(traced);
    const uint wave_csm = WaveActiveSum(csm);
    if (WaveIsFirstLane() && (wave_valid != 0 || wave_csm != 0))
    {
        InterlockedAdd(gValidInGroup, wave_valid);
        InterlockedAdd(gHitsInGroup, wave_hits);
        InterlockedAdd(gTracedInGroup, wave_traced);
        InterlockedAdd(gCsmInGroup, wave_csm);
    }
    GroupMemoryBarrierWithGroupSync();
    if (lane == 0 && (gValidInGroup != 0 || gCsmInGroup != 0))
    {
        InterlockedAdd(gCounts[gStage].x, gValidInGroup);
        InterlockedAdd(gCounts[gStage].y, gHitsInGroup);
        InterlockedAdd(gCounts[gStage].z, gTracedInGroup);
        InterlockedAdd(gCounts[gStage].w, gCsmInGroup);
    }
}
