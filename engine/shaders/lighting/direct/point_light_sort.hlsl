#include "shared/point_light.hlsli"
#include "common/bitonic_sort.hlsli"
#include "lighting/direct/point_light_data.hlsli"

StructuredBuffer<PointLightConstants> gPointLights : register(t0);
RWBuffer<uint> gSortedIndices : register(u0);

ConstantBuffer<PointLightSortConstants> gPoints : register(b0);

[numthreads(kSortThreadCount, 1, 1)]
void computeShader(uint lane : SV_GroupIndex)
{
    const uint padded_count = getBitonicPaddedCount(gPoints.count);
    for (uint index = lane; index < padded_count; index += kSortThreadCount)
    {
        uint2 entry = kInvalidSortEntry;
        if (index < gPoints.count)
        {
            const PointLightConstants light = gPointLights[index];
            if (light.radius > 0.0)
            {
                const float3 offset = light.position - gPoints.eye;
                // Positive float bits preserve distance order. Reserve a separate key for inactive lights.
                entry = uint2(asuint(dot(offset, offset)), index);
            }
        }
        gSortEntries[index] = entry;
    }
    sortBitonicEntries(lane, padded_count);

    for (uint index = lane; index < gPoints.count; index += kSortThreadCount)
    {
        gSortedIndices[index] = gSortEntries[index].y;
    }
}
