#ifdef BOREAL_TERRAIN_GBUFFER
static const float4x4 gWorld = float4x4(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1);
#endif

cbuffer CameraCB : register(b0)
{
#ifndef BOREAL_TERRAIN_GBUFFER
    float4x4 gWorld;
#endif
    float4x4 gViewProjection;
}

float4 projectMeshWorldPosition(float4 world_position)
{
    precise float4 clip_position = mul(gViewProjection, world_position);
    return clip_position;
}

float4 transformMeshPositionToClipSpace(float3 position)
{
    return projectMeshWorldPosition(mul(gWorld, float4(position, 1.0)));
}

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
