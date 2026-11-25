#include "mesh_transform.hlsli"

#ifdef ALPHA_MASKED
#include "mesh_material.hlsli"

struct DepthVertex
{
    float4 position : SV_POSITION;
    float2 uv : TEXCOORD0;
    float alpha : COLOR0;
};

DepthVertex vertexShader(float3 position : POSITION, float2 uv : TEXCOORD0, float4 color : COLOR0)
{
    DepthVertex output;
    output.position = transformMeshPositionToClipSpace(position);
    output.uv = uv;
    output.alpha = color.a;
    return output;
}

void pixelShader(DepthVertex input)
{
    const float alpha = gBaseColorTexture.Sample(gLinearWrapSampler, input.uv).a;
    clipMaterialAlpha(alpha, input.alpha);
}
#else
float4 vertexShader(float3 position : POSITION) : SV_POSITION
{
    return transformMeshPositionToClipSpace(position);
}
#endif
