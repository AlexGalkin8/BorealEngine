#ifndef BOREAL_MESH_MATERIAL_HLSLI
#define BOREAL_MESH_MATERIAL_HLSLI

#include "static_samplers.hlsli"

struct MeshMaterial
{
    float4 base_color_factor;
    float3 emissive_factor;
    float normal_scale;
    float roughness_factor;
    float metallic_factor;
    uint texture_type;
    float alpha_cutoff;
    uint flags;
    float occlusion_strength;
};

#if !defined(BOREAL_GPU_TRANSLUCENCY) && !defined(BOREAL_GPU_GBUFFER) && !defined(BOREAL_BATCHED_SHADOWS)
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
    float gOcclusionStrength;
}

MeshMaterial loadMeshMaterial()
{
    const MeshMaterial material = { gBaseColorFactor, gEmissiveFactor, gNormalScale, gRoughnessFactor, gMetallicFactor,
        gMaterialTextureType, gAlphaCutoff, gMaterialFlags, gOcclusionStrength };
    return material;
}
#endif

// Match the material flags in rendermeshcache.hpp.
static const uint kMaterialFlagClampBaseColorU = 1u << 0;
static const uint kMaterialFlagUnlit = 1u << 1;
static const uint kMaterialFlagSpecularGlossiness = 1u << 2;
static const uint kMaterialSpecularFactorShift = 8;

bool isUnlitMaterial(uint flags)
{
    return (flags & kMaterialFlagUnlit) != 0;
}

float4 sampleBaseColor(Texture2D<float4> texture_source, float2 uv, uint flags)
{
    if ((flags & kMaterialFlagClampBaseColorU) != 0)
    {
        return texture_source.Sample(gLinearClampUSampler, uv);
    }

    return texture_source.Sample(gLinearWrapSampler, uv);
}

float sampleMaterialOcclusion(Texture2D<float4> occlusion_texture, float2 uv, float strength)
{
    return strength > 0.0 ? lerp(1.0, occlusion_texture.Sample(gLinearWrapSampler, uv).r, strength) : 1.0;
}

void clipMaterialAlpha(float texture_alpha, float vertex_alpha, float color_factor_alpha, float cutoff)
{
    if (cutoff >= 0.0)
    {
        clip(texture_alpha * vertex_alpha * color_factor_alpha - cutoff);
    }
}

#if !defined(BOREAL_GPU_TRANSLUCENCY) && !defined(BOREAL_GPU_GBUFFER) && !defined(BOREAL_BATCHED_SHADOWS)
bool isUnlitMaterial() { return isUnlitMaterial(gMaterialFlags); }
float4 sampleBaseColor(float2 uv) { return sampleBaseColor(gBaseColorTexture, uv, gMaterialFlags); }
float sampleMaterialOcclusion(Texture2D<float4> texture_source, float2 uv) { return sampleMaterialOcclusion(texture_source, uv, gOcclusionStrength); }

void clipMaterialAlpha(float texture_alpha, float vertex_alpha)
{
    clipMaterialAlpha(texture_alpha, vertex_alpha, gBaseColorFactor.a, gAlphaCutoff);
}
#endif

#endif
