#include "mesh_transform.hlsli"

#ifdef ALPHA_MASKED

#include "mesh_material.hlsli"

struct DepthVertex
{
    float4 position : SV_POSITION;
    float2 uv : TEXCOORD0;
    float alpha : COLOR0;
};

DepthVertex vertexShader(float3 position : POSITION, float2 uv : TEXCOORD0, float4 color : COLOR0
#if defined(BOREAL_FOLIAGE) || defined(BOREAL_GPU_MESH_INSTANCES)
    , uint instance_id : SV_InstanceID
#endif
)
{
    DepthVertex output;
#ifdef BOREAL_GPU_MESH_INSTANCES
    output.position = projectMeshWorldPosition(mul(getMeshInstance(instance_id).world, float4(position, 1.0)));
#elif defined(BOREAL_FOLIAGE)
    output.position = projectMeshWorldPosition(transformFoliagePositionToWorldSpace(position, gFoliageInstances[instance_id]));
#else
    output.position = transformMeshPositionToClipSpace(position);
#endif
    output.uv = uv;
    output.alpha = color.a;
    return output;
}

#ifdef OBJECT_PICKING
cbuffer ObjectPickCB : register(b2)
{
    uint gObjectId;
}

float pixelShader(DepthVertex input) : SV_TARGET
{
    clipMaterialAlpha(sampleBaseColor(input.uv).a, input.alpha);
    return float(gObjectId);
}
#else
void pixelShader(DepthVertex input)
{
    const float alpha = sampleBaseColor(input.uv).a;
    clipMaterialAlpha(alpha, input.alpha);
}
#endif

#else

#ifdef BOREAL_GPU_MESH_INSTANCES
float4 vertexShader(float3 position : POSITION, uint instance_id : SV_InstanceID) : SV_POSITION
{
    return projectMeshWorldPosition(mul(getMeshInstance(instance_id).world, float4(position, 1.0)));
}
#else
float4 vertexShader(float3 position : POSITION) : SV_POSITION
{
    return transformMeshPositionToClipSpace(position);
}
#endif

#endif
