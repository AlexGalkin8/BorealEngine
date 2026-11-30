#ifndef BOREAL_MESH_MATERIAL_HLSLI
#define BOREAL_MESH_MATERIAL_HLSLI

#include "static_samplers.hlsli"

Texture2D<float4> gBaseColorTexture : register(t0);

cbuffer MaterialCB : register(b1)
{
    float4 gBaseColorFactor;
    float3 gEmissiveFactor;
    float gNormalScale;
    float gRoughnessFactor;
    float gMetallicFactor;
    uint gMaterialTextureType;
    float gAlphaCutoff;
    uint gMaterialFlags;
}

// Match the material flags in rendermeshcache.hpp.
static const uint kMaterialFlagClampBaseColorU = 1u << 0;
static const uint kMaterialFlagUnlit = 1u << 1;

bool isUnlitMaterial()
{
    return (gMaterialFlags & kMaterialFlagUnlit) != 0;
}

float4 sampleBaseColor(float2 uv)
{
    if ((gMaterialFlags & kMaterialFlagClampBaseColorU) != 0)
    {
        return gBaseColorTexture.Sample(gLinearClampUSampler, uv);
    }

    return gBaseColorTexture.Sample(gLinearWrapSampler, uv);
}

void clipMaterialAlpha(float texture_alpha, float vertex_alpha)
{
    if (gAlphaCutoff >= 0.0)
    {
        clip(texture_alpha * vertex_alpha * gBaseColorFactor.a - gAlphaCutoff);
    }
}

#endif
