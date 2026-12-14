#include "gi/rsm_bvh.hlsli"

ByteAddressBuffer gUpdates : register(t0);
RWStructuredBuffer<BvhNode> gTlasNodes : register(u0);
RWStructuredBuffer<RsmBvhInstance> gInstances : register(u1);

cbuffer RsmBvhRefitConstants : register(b0)
{
    uint gByteOffset;
    uint gUpdateCount;
    uint gMode;
    uint gPadding;
}

static const uint kInstanceUpdateMode = 0;
static const uint kInstanceUpdateBytes = 164;
static const float kEmptyBoundsMin = 3.402823466e38;
static const float kBoundsPaddingScale = 8.0 * 1.192092896e-7;

float4x4 loadUpdateMatrix(uint offset)
{
    // Each CPU matrix is packed column-major.
    return transpose(float4x4(
        asfloat(gUpdates.Load4(offset)),
        asfloat(gUpdates.Load4(offset + 16)),
        asfloat(gUpdates.Load4(offset + 32)),
        asfloat(gUpdates.Load4(offset + 48))));
}

void updateTlasLeaf(uint record)
{
    const uint leaf_index = gUpdates.Load(record);
    const uint instance_index = gUpdates.Load(record + 4);
    RsmBvhInstance instance = gInstances[instance_index];
    instance.world_to_local = loadUpdateMatrix(record + 72);
    instance.active = gUpdates.Load(record + 160);
    gInstances[instance_index] = instance;

    BvhNode leaf = gTlasNodes[leaf_index];
    if (instance.active != 0)
    {
        const float4x4 world = loadUpdateMatrix(record + 8);
        const float3 local_min = asfloat(gUpdates.Load3(record + 136));
        const float3 local_max = asfloat(gUpdates.Load3(record + 148));
        const float3 world_center = mul(world, float4(local_min * 0.5 + local_max * 0.5, 1.0)).xyz;
        const float3x3 absolute_basis = abs((float3x3)world);
        const float3 world_extent = mul(absolute_basis, local_max * 0.5 - local_min * 0.5);
        // Keep the refitted box conservative when cancellation rounds an edge inward.
        const float3 translation = mul(world, float4(0.0, 0.0, 0.0, 1.0)).xyz;
        const float3 error_scale = abs(translation) + mul(absolute_basis, max(abs(local_min), abs(local_max)));
        const float3 padded_extent = world_extent + error_scale * kBoundsPaddingScale;
        leaf.bounds_min = world_center - padded_extent;
        leaf.bounds_max = world_center + padded_extent;
    }
    else
    {
        // An inverted box has no effect on a parent's union with a valid sibling.
        leaf.bounds_min = kEmptyBoundsMin;
        leaf.bounds_max = -kEmptyBoundsMin;
    }
    gTlasNodes[leaf_index] = leaf;
}

void refitTlasInterior(uint node_index)
{
    BvhNode node = gTlasNodes[node_index];
    const BvhNode left = gTlasNodes[node_index + 1];
    const BvhNode right = gTlasNodes[left.escape_index];
    node.bounds_min = min(left.bounds_min, right.bounds_min);
    node.bounds_max = max(left.bounds_max, right.bounds_max);
    gTlasNodes[node_index] = node;
}

[numthreads(64, 1, 1)]
void computeShader(uint3 thread_id : SV_DispatchThreadID)
{
    if (thread_id.x >= gUpdateCount)
    {
        return;
    }

    if (gMode == kInstanceUpdateMode)
    {
        updateTlasLeaf(gByteOffset + thread_id.x * kInstanceUpdateBytes);
    }
    else
    {
        refitTlasInterior(gUpdates.Load(gByteOffset + thread_id.x * 4));
    }
}
