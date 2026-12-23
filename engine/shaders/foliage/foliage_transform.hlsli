#ifndef BOREAL_FOLIAGE_TRANSFORM_HLSLI
#define BOREAL_FOLIAGE_TRANSFORM_HLSLI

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

#endif // BOREAL_FOLIAGE_TRANSFORM_HLSLI
