#include "common/bitonic_sort.hlsli"
#include "lighting/direct/point_light_data.hlsli"

StructuredBuffer<PointLight> gPointLights : register(t0);
RWBuffer<uint> gSortedIndices : register(u0);

cbuffer PointLightSortConstants : register(b0)
{
    float3 gCameraPosition;
    uint gLightCount;
}

[numthreads(kSortThreadCount, 1, 1)]
void computeShader(uint lane : SV_GroupIndex)
{
    const uint padded_count = getBitonicPaddedCount(gLightCount);
    for (uint index = lane; index < padded_count; index += kSortThreadCount)
    {
        uint2 entry = kInvalidSortEntry;
        if (index < gLightCount)
        {
            const PointLight light = gPointLights[index];
            if (light.radius > 0.0)
            {
                const float3 offset = light.position - gCameraPosition;
                // Positive float bits preserve distance order. Reserve a separate key for inactive lights.
                entry = uint2(asuint(dot(offset, offset)), index);
            }
        }
        gSortEntries[index] = entry;
    }
    sortBitonicEntries(lane, padded_count);

    for (uint index = lane; index < gLightCount; index += kSortThreadCount)
    {
        gSortedIndices[index] = gSortEntries[index].y;
    }
}
