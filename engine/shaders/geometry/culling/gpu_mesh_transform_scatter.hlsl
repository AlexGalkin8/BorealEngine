#include "geometry/mesh_instance.hlsli"

ByteAddressBuffer gTransformUpdates : register(t0);
RWStructuredBuffer<MeshInstance> gMeshInstances : register(u0);

cbuffer ScatterConstants : register(b0)
{
    uint gByteOffset;
    uint gUpdateCount;
    uint gFrameIndex;
}

[numthreads(64, 1, 1)]
void computeShader(uint3 thread_id : SV_DispatchThreadID)
{
    if (thread_id.x >= gUpdateCount)
    {
        return;
    }

    // CPU matrices are packed as four columns after the instance index.
    const uint record = gByteOffset + thread_id.x * 92;
    const uint instance_index = gTransformUpdates.Load(record);
    const float4x4 world = transpose(float4x4(
        asfloat(gTransformUpdates.Load4(record + 4)),
        asfloat(gTransformUpdates.Load4(record + 20)),
        asfloat(gTransformUpdates.Load4(record + 36)),
        asfloat(gTransformUpdates.Load4(record + 52))));
    const float3 center = asfloat(gTransformUpdates.Load3(record + 68));
    const float3 extent = asfloat(gTransformUpdates.Load3(record + 80));

    MeshInstance instance = gMeshInstances[instance_index];
    instance.previous_world = instance.world;
    instance.world = world;
    instance.has_history = 1;
    instance.transform_frame = gFrameIndex;
    instance.bounds_center = mul(world, float4(center, 1.0)).xyz;
    instance.bounds_half_extents = mul(abs((float3x3)world), extent);
    gMeshInstances[instance_index] = instance;
}
