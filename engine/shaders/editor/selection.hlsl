#include "common/color.hlsli"
#include "geometry/mesh_transform.hlsli"
#include "geometry/mesh_material.hlsli"

cbuffer SelectionConstants : register(b2)
{
    uint gBlended;
}

struct SelectionVertex
{
    float4 position : SV_POSITION;
    float2 uv : TEXCOORD0;
    float4 color : COLOR0;
};

SelectionVertex vertexShader(float3 position : POSITION, float2 uv : TEXCOORD0, float4 color : COLOR0, uint id : SV_InstanceID)
{
    SelectionVertex output;
    output.position = projectMeshWorldPosition(transformMeshPositionToWorldSpace(position, loadMeshVertexTransform(id)));
    output.uv = uv;
    output.color = color;
    return output;
}

float4 pixelShader(SelectionVertex input) : SV_TARGET
{
    const float4 base = sampleBaseColor(input.uv);
    clipMaterialAlpha(base.a, input.color.a);
    const float4 color = base * input.color * gMeshMaterial.base_color_factor;
    if (gBlended != 0 && color.a <= 0.0) discard;
    return float4(encodeSrgb(saturate(color.rgb + 0.12)), 1.0);
}
