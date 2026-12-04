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
#ifdef BOREAL_FOLIAGE
    , uint instance_id : SV_InstanceID
#endif
)
{
    DepthVertex output;
#ifdef BOREAL_FOLIAGE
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

float4 vertexShader(float3 position : POSITION) : SV_POSITION
{
    return transformMeshPositionToClipSpace(position);
}

#endif
