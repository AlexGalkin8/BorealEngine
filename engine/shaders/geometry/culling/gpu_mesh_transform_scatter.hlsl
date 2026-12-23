#include "shared/culling.hlsli"

ByteAddressBuffer gTransformUpdates : register(t0);
RWStructuredBuffer<MeshInstance> gMeshInstances : register(u0);

ConstantBuffer<ScatterConstants> gCull : register(b0);

[numthreads(kMeshCullingGroupSize, 1, 1)]
void computeShader(uint3 thread_id : SV_DispatchThreadID)
{
    if (thread_id.x >= gCull.count)
    {
        return;
    }

    const uint record = gCull.byte_offset + thread_id.x * sizeof(ScatterTransform);
    const ScatterTransform update = gTransformUpdates.Load<ScatterTransform>(record);
    const uint instance_index = update.instance;
    const float4x4 world = update.world;
    const float3 center = update.local_bounds.center;
    const float3 extent = update.local_bounds.half_extents;

    MeshInstance instance = gMeshInstances[instance_index];
    instance.previous_world = instance.world;
    instance.world = world;
    instance.has_history = 1;
    instance.transform_frame = gCull.frame_index;
    instance.bounds.center = mul(world, float4(center, 1.0)).xyz;
    instance.bounds.half_extents = mul(abs((float3x3)world), extent);
    gMeshInstances[instance_index] = instance;
}
