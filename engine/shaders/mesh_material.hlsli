#ifndef BOREAL_MESH_MATERIAL_HLSLI
#define BOREAL_MESH_MATERIAL_HLSLI

#include "static_samplers.hlsli"

Texture2D<float4> gBaseColorTexture : register(t0);

cbuffer MaterialCB : register(b1)
{
    float4 gBaseColorFactor;
    float gNormalScale;
    float gRoughnessFactor;
    float gMetallicFactor;
    uint gMaterialTextureType;
    float gAlphaCutoff;
}

void clipMaterialAlpha(float texture_alpha, float vertex_alpha)
{
    if (gAlphaCutoff >= 0.0)
    {
        clip(texture_alpha * vertex_alpha * gBaseColorFactor.a - gAlphaCutoff);
    }
}

#endif
