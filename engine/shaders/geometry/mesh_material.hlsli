#ifndef BOREAL_MESH_MATERIAL_HLSLI
#define BOREAL_MESH_MATERIAL_HLSLI

#include "shared/material.hlsli"
#include "common/static_samplers.hlsli"

typedef MaterialConstants MeshMaterial;

#if !defined(BOREAL_GPU_TRANSLUCENCY) && !defined(BOREAL_GPU_GBUFFER) && !defined(BOREAL_BATCHED_SHADOWS) && \
    !defined(BOREAL_MESH_MATERIAL_NO_BINDINGS)
Texture2D<float4> gBaseColorTexture : register(t0);

ConstantBuffer<MaterialConstants> gMeshMaterial : register(b1);

MeshMaterial loadMeshMaterial()
{
    return gMeshMaterial;
}
#endif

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
bool isUnlitMaterial() { return isUnlitMaterial(gMeshMaterial.flags); }
float4 sampleBaseColor(float2 uv) { return sampleBaseColor(gBaseColorTexture, uv, gMeshMaterial.flags); }
float sampleMaterialOcclusion(Texture2D<float4> texture_source, float2 uv)
{
    return sampleMaterialOcclusion(texture_source, uv, gMeshMaterial.occlusion_strength);
}

void clipMaterialAlpha(float texture_alpha, float vertex_alpha)
{
    clipMaterialAlpha(texture_alpha, vertex_alpha, gMeshMaterial.base_color_factor.a, gMeshMaterial.alpha_cutoff);
}
#endif

#endif
