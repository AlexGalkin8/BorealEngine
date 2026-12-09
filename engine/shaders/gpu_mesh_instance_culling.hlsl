#include "frustum_culling.hlsli"

struct BatchWork
{
    uint first_instance;
    uint instance_count;
    uint batch_instance_offset;
    uint batch_index;
    uint index_count;
};

StructuredBuffer<CullingAABB> gMeshInstanceBounds : register(t0);
StructuredBuffer<BatchWork> gBatchWork : register(t1);
RWStructuredBuffer<uint> gVisibleInstances : register(u0);
RWBuffer<uint> gIndirectArguments : register(u1);

cbuffer CullingConstants : register(b0)
{
    float4 gFrustumPlanes[6];
}

static const uint kArgumentWords = 5;

[numthreads(64, 1, 1)]
void computeShader(uint3 group_id : SV_GroupID, uint group_index : SV_GroupIndex)
{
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
        visible = isVisible(gMeshInstanceBounds[instance_index], gFrustumPlanes);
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
