#ifndef BOREAL_MASKED_MESH_DEPTH_HLSLI
#define BOREAL_MASKED_MESH_DEPTH_HLSLI

#ifdef BOREAL_BATCHED_SHADOWS
struct ShadowDrawData
{
    float4x4 world;
    float alpha_cutoff;
    float alpha_factor;
    uint material_flags;
    uint texture_index;
};

StructuredBuffer<ShadowDrawData> gShadowDraws : register(t5);
#ifdef ALPHA_MASKED
Texture2D<float4> gShadowTextures[] : register(t8);
#endif
#endif

#include "geometry/mesh_transform.hlsli"

#ifdef ALPHA_MASKED

#include "geometry/mesh_material.hlsli"

struct DepthVertex
{
    float4 position : SV_POSITION;
    float2 uv : TEXCOORD0;
    float alpha : COLOR0;
};

DepthVertex vertexShader(float3 position : POSITION, float2 uv : TEXCOORD0, float4 color : COLOR0, uint instance_id : SV_InstanceID)
{
    DepthVertex output;
    const MeshVertexTransform transform = loadMeshVertexTransform(instance_id);
    output.position = projectMeshWorldPosition(transformMeshPositionToWorldSpace(position, transform));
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
#ifdef BOREAL_BATCHED_SHADOWS
    const ShadowDrawData draw = gShadowDraws[gShadowDrawIndex];
    const Texture2D<float4> texture_source = gShadowTextures[NonUniformResourceIndex(draw.texture_index)];
    const float alpha = sampleBaseColor(texture_source, input.uv, draw.material_flags).a;
    clipMaterialAlpha(alpha, input.alpha, draw.alpha_factor, draw.alpha_cutoff);
#else
    const float alpha = sampleBaseColor(input.uv).a;
    clipMaterialAlpha(alpha, input.alpha);
#endif
}
#endif

#else

float4 vertexShader(float3 position : POSITION, uint instance_id : SV_InstanceID) : SV_POSITION
{
    const MeshVertexTransform transform = loadMeshVertexTransform(instance_id);
    return projectMeshWorldPosition(transformMeshPositionToWorldSpace(position, transform));
}

#endif

#endif // BOREAL_MASKED_MESH_DEPTH_HLSLI
