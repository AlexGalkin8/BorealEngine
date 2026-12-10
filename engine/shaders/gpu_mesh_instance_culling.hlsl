#include "frustum_culling.hlsli"
#include "mesh_instance.hlsli"

struct BatchWork
{
    uint first_instance;
    uint instance_count;
    uint batch_instance_offset;
    uint batch_index;
    uint index_count;
};

struct TranslucentCandidate
{
    uint instance_index;
    uint index_count;
};

StructuredBuffer<MeshInstance> gMeshInstances : register(t0);
StructuredBuffer<BatchWork> gBatchWork : register(t1);
StructuredBuffer<TranslucentCandidate> gTranslucentOrder : register(t2);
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

static const uint kArgumentWords = 5;
static const uint kGroupSize = 64;
groupshared uint gVisibilityPrefix[kGroupSize];

bool isInstanceVisible(uint instance_index)
{
    const MeshInstance instance = gMeshInstances[instance_index];
    const CullingAABB bounds = { instance.bounds_center, instance.bounds_half_extents };
    return isVisible(bounds, gFrustumPlanes);
}

void compactTranslucency(uint lane)
{
    // One group preserves sort order across tiles. Each visible candidate also enables its indirect draw.
    uint visible_offset = 0;
    for (uint first = 0; first < gTranslucentCount; first += kGroupSize)
    {
        const uint sorted_index = first + lane;
        TranslucentCandidate candidate = (TranslucentCandidate)0;
        bool visible = false;
        if (sorted_index < gTranslucentCount)
        {
            candidate = gTranslucentOrder[sorted_index];
            visible = isInstanceVisible(candidate.instance_index);
        }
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
            gVisibleInstances[compact_index] = candidate.instance_index;
            // The draw's sorted slot resolves to its compacted index, even when earlier draws were culled.
            gVisibleInstances[gOpaqueCount + gTranslucentCount + sorted_index] = compact_index;
            const uint argument_offset = (gBatchCount + sorted_index) * kArgumentWords;
            gIndirectArguments[argument_offset] = candidate.index_count;
            gIndirectArguments[argument_offset + 1] = 1;
        }
        visible_offset += gVisibilityPrefix[kGroupSize - 1];
        GroupMemoryBarrierWithGroupSync();
    }
    if (lane == 0)
    {
        gIndirectArguments[(gBatchCount + gTranslucentCount) * kArgumentWords] = visible_offset;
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
