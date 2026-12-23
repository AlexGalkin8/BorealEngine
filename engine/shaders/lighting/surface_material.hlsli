#ifndef BOREAL_SURFACE_MATERIAL_HLSLI
#define BOREAL_SURFACE_MATERIAL_HLSLI

#include "geometry/gbuffer.hlsli"
#include "lighting/brdf.hlsli"

// Decode only the material channels requested by the caller. Keep the texture bindings
// and early depth, unlit and coverage tests local to each pass.
float specularDiffuseWeight(float3 f0)
{
    return 1.0 - max(f0.r, max(f0.g, f0.b));
}

void decodeDirectMaterial(float3 albedo, float metallic, float4 specular, out float3 f0, out float diffuse_weight)
{
    if (specular.a > 0.0)
    {
        f0 = specular.rgb;
        diffuse_weight = specularDiffuseWeight(f0);
    }
    else
    {
        f0 = lerp(kDielectricF0, albedo, metallic);
        diffuse_weight = 1.0 - metallic;
    }
}

float3 materialF0(float3 albedo, float metallic, float4 specular)
{
    float3 f0;
    float diffuse_weight;
    decodeDirectMaterial(albedo, metallic, specular, f0, diffuse_weight);
    return f0;
}

float indirectDiffuseWeight(float weight, float4 specular)
{
    // Direct GGX accounts for Fresnel in the BRDF. Diffuse IBL and GI need the dielectric loss here.
    return specular.a > 0.0 ? weight : weight * (1.0 - kDielectricF0);
}

float3 loadIndirectDiffuseReflectance(int3 pixel, float3 albedo, float occlusion, Texture2D<float2> material, Texture2D<float4> specular)
{
    const float4 specular_data = specular.Load(pixel);
    const float weight = specular_data.a > 0.0 ? specularDiffuseWeight(specular_data.rgb) : 1.0 - material.Load(pixel).g;
    return albedo * (saturate(indirectDiffuseWeight(weight, specular_data)) * saturate(occlusion));
}

#endif // BOREAL_SURFACE_MATERIAL_HLSLI
