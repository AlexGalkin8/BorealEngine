#include "frustum_culling.hlsli"
#include "gpu_mesh_culling.hlsli"
#include "mesh_instance.hlsli"

StructuredBuffer<MeshInstance> gMeshInstances : register(t0);
StructuredBuffer<BatchWork> gBatchWork : register(t1);
RWStructuredBuffer<uint> gVisibleInstances : register(u0);
RWBuffer<uint> gIndirectArguments : register(u1);

cbuffer CullingConstants : register(b0)
{
    float4 gFrustumPlanes[6];
    uint gOpaqueGroupCount;
    uint gOpaqueCount;
    uint gBatchCount;
    uint gTranslucentCount;
}

groupshared uint gVisibilityPrefix[kGroupSize];

bool isInstanceVisible(uint instance_index)
{
    const MeshInstance instance = gMeshInstances[instance_index];
    const CullingAABB bounds = { instance.bounds_center, instance.bounds_half_extents };
    return isVisible(bounds, gFrustumPlanes);
}

void compactTranslucency(uint lane)
{
    // A single group compacts the translucent draws before depth sorting.
    uint visible_offset = 0;
    for (uint first = 0; first < gTranslucentCount; first += kGroupSize)
    {
        const uint draw_index = first + lane;
        const uint instance_index = gOpaqueCount + draw_index;
        const bool visible = draw_index < gTranslucentCount && isInstanceVisible(instance_index);
        gVisibilityPrefix[lane] = visible ? 1 : 0;
        GroupMemoryBarrierWithGroupSync();

        for (uint stride = 1; stride < kGroupSize; stride *= 2)
        {
            const uint preceding = lane >= stride ? gVisibilityPrefix[lane - stride] : 0;
            GroupMemoryBarrierWithGroupSync();
            gVisibilityPrefix[lane] += preceding;
            GroupMemoryBarrierWithGroupSync();
        }

        if (visible)
        {
            const uint compact_index = gOpaqueCount + visible_offset + gVisibilityPrefix[lane] - 1;
            gVisibleInstances[compact_index] = instance_index;
        }
        visible_offset += gVisibilityPrefix[kGroupSize - 1];
        GroupMemoryBarrierWithGroupSync();
    }
    if (lane == 0)
    {
        gVisibleInstances[gOpaqueCount + gTranslucentCount] = visible_offset;
        gIndirectArguments[gBatchCount * kArgumentWords + 1] = visible_offset;
    }
}

[numthreads(kGroupSize, 1, 1)]
void computeShader(uint3 group_id : SV_GroupID, uint group_index : SV_GroupIndex)
{
    if (group_id.x == gOpaqueGroupCount)
    {
        compactTranslucency(group_index);
        return;
    }

    const BatchWork work = gBatchWork[group_id.x];
    const uint argument_offset = work.batch_index * kArgumentWords;
    // Each batch's first group sets IndexCountPerInstance. The clear initializes all other arguments.
    if (group_index == 0 && work.first_instance == work.batch_instance_offset)
    {
        gIndirectArguments[argument_offset] = work.index_count;
    }

    const uint instance_index = work.first_instance + group_index;
    bool visible = false;
    if (group_index < work.instance_count)
    {
        visible = isInstanceVisible(instance_index);
    }
    const uint count = WaveActiveCountBits(visible);
    if (count == 0)
    {
        return;
    }
    const uint local_index = WavePrefixCountBits(visible);
    uint offset = 0;
    if (WaveIsFirstLane())
    {
        // Every wave belongs to a single batch, so it reserves one range in that batch's InstanceCount.
        InterlockedAdd(gIndirectArguments[argument_offset + 1], count, offset);
    }
    offset = WaveReadLaneFirst(offset);
    if (visible)
    {
        gVisibleInstances[work.batch_instance_offset + offset + local_index] = instance_index;
    }
}
