#include "gi/software_gi_common.hlsli"

StructuredBuffer<SoftwareGiRay> gRays : register(t0);
ByteAddressBuffer gHits : register(t1);
RWStructuredBuffer<uint2> gCounts : register(u0);

cbuffer RayTraceStats : register(b0)
{
    uint gRayCount;
    uint gStage;
    uint gClosestHit;
}

groupshared uint gValidInGroup;
groupshared uint gHitsInGroup;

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
    }
    GroupMemoryBarrierWithGroupSync();

    uint valid = 0;
    uint hits = 0;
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
        }
    }

    const uint wave_valid = WaveActiveSum(valid);
    const uint wave_hits = WaveActiveSum(hits);
    if (WaveIsFirstLane() && wave_valid != 0)
    {
        InterlockedAdd(gValidInGroup, wave_valid);
        InterlockedAdd(gHitsInGroup, wave_hits);
    }
    GroupMemoryBarrierWithGroupSync();
    if (lane == 0 && gValidInGroup != 0)
    {
        InterlockedAdd(gCounts[gStage].x, gValidInGroup);
        InterlockedAdd(gCounts[gStage].y, gHitsInGroup);
    }
}
