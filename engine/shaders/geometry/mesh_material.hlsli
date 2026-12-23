#ifndef BOREAL_MESH_MATERIAL_HLSLI
#define BOREAL_MESH_MATERIAL_HLSLI

#include "common/static_samplers.hlsli"

struct MeshMaterial
{
    float4 base_color_factor;
    float3 emissive_factor;
    float normal_scale;
    float roughness_factor;
    float metallic_factor;
    uint texture_type;
    float alpha_cutoff;
    // Same packed layout as gMaterialFlags, also used by indirect draws.
    uint flags;
    float occlusion_strength;
};

#if !defined(BOREAL_GPU_TRANSLUCENCY) && !defined(BOREAL_GPU_GBUFFER) && !defined(BOREAL_BATCHED_SHADOWS) && \
    !defined(BOREAL_MESH_MATERIAL_NO_BINDINGS)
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
    // Bits 0-7 hold material flags. The upper bytes hold the specular R, G and B factors for specular-glossiness.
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

// Match the bit assignments in rendermeshcache.hpp.
// Bit 0 clamps only U on the base color map. V still wraps.
static const uint kMaterialFlagClampBaseColorU = 1u << 0;
// Bit 1 bypasses lighting for unlit materials.
static const uint kMaterialFlagUnlit = 1u << 1;
// Bit 2 selects the specular-glossiness workflow and makes the packed RGB factors valid.
static const uint kMaterialFlagSpecularGlossiness = 1u << 2;
// Bit 3 marks BC5 normal maps, whose positive Z is reconstructed from XY.
static const uint kMaterialFlagNormalXY = 1u << 3;
// The three 8-bit specular factors start at bits 8, 16 and 24 respectively.
static const uint kMaterialSpecularFactorShift = 8;

float3 decodeMaterialNormal(float3 sample_rgb, uint flags)
{
    // In RGB normal maps, B values below 0.5 decode to negative Z.
    float3 normal = sample_rgb * 2.0 - 1.0;
    if ((flags & kMaterialFlagNormalXY) != 0)
    {
        // BC5 stores XY without a Z sign. Reconstruct positive Z and clamp the radicand for filtering and quantization.
        normal.z = sqrt(saturate(1.0 - dot(normal.xy, normal.xy)));
    }
    return normal;
}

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

#if !defined(BOREAL_GPU_TRANSLUCENCY) && !defined(BOREAL_GPU_GBUFFER) && !defined(BOREAL_BATCHED_SHADOWS) && \
    !defined(BOREAL_MESH_MATERIAL_NO_BINDINGS)
bool isUnlitMaterial() { return isUnlitMaterial(gMaterialFlags); }
float4 sampleBaseColor(float2 uv) { return sampleBaseColor(gBaseColorTexture, uv, gMaterialFlags); }
float sampleMaterialOcclusion(Texture2D<float4> texture_source, float2 uv) { return sampleMaterialOcclusion(texture_source, uv, gOcclusionStrength); }

void clipMaterialAlpha(float texture_alpha, float vertex_alpha)
{
    clipMaterialAlpha(texture_alpha, vertex_alpha, gBaseColorFactor.a, gAlphaCutoff);
}
#endif

#endif
