#ifdef BOREAL_TERRAIN_GBUFFER
static const float4x4 gWorld = float4x4(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1);
#endif

cbuffer CameraCB : register(b0)
{
#if !defined(BOREAL_TERRAIN_GBUFFER) && !defined(BOREAL_GPU_MESH_INSTANCES) && !defined(BOREAL_GPU_TRANSLUCENCY)
    float4x4 gWorld;
#endif
    float4x4 gViewProjection;
#ifdef BOREAL_GPU_MESH_INSTANCES
    float4x4 gPreviousInstanceViewProjection;
    uint gFirstVisibleInstance;
    uint gMeshMotionHistory;
#elif defined(BOREAL_GPU_TRANSLUCENCY)
    uint gTranslucentLookupIndex;
#endif
}

float4 projectMeshWorldPosition(float4 world_position)
{
    precise float4 clip_position = mul(gViewProjection, world_position);
    return clip_position;
}

#if defined(BOREAL_GPU_MESH_INSTANCES) || defined(BOREAL_GPU_TRANSLUCENCY)
#include "mesh_instance.hlsli"

StructuredBuffer<MeshInstance> gMeshInstances : register(t5);
StructuredBuffer<uint> gVisibleMeshInstances : register(t6);

#ifdef BOREAL_GPU_MESH_INSTANCES
MeshInstance getMeshInstance(uint instance_id)
{
    return gMeshInstances[gVisibleMeshInstances[gFirstVisibleInstance + instance_id]];
}
#else
float4x4 getTranslucentWorldMatrix()
{
    const uint compact_index = gVisibleMeshInstances[gTranslucentLookupIndex];
    return gMeshInstances[gVisibleMeshInstances[compact_index]].world;
}
#endif
#else
float4 transformMeshPositionToClipSpace(float3 position)
{
    return projectMeshWorldPosition(mul(gWorld, float4(position, 1.0)));
}
#endif

#ifdef BOREAL_FOLIAGE
struct FoliageInstanceData
{
    float3 position;
    float scale;
    float2 yaw_sin_cos;
};

StructuredBuffer<FoliageInstanceData> gFoliageInstances : register(t5);

float3 rotateFoliageVector(float3 value, FoliageInstanceData instance)
{
    const float s = instance.yaw_sin_cos.x;
    const float c = instance.yaw_sin_cos.y;
    return float3(c * value.x + s * value.z, value.y, c * value.z - s * value.x);
}

float4 transformFoliagePositionToWorldSpace(float3 position, FoliageInstanceData instance)
{
    const float3 model_position = mul(gWorld, float4(position, 1.0)).xyz;
    return float4(rotateFoliageVector(model_position, instance) * instance.scale + instance.position, 1.0);
}
#endif
