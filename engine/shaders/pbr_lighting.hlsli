#ifndef BOREAL_PBR_LIGHTING_HLSLI
#define BOREAL_PBR_LIGHTING_HLSLI

#include "brdf.hlsli"

float3 calculatePBRLighting(float3 normal, float3 view_dir, float3 light_dir, float3 albedo, float2 material, float n_dot_l)
{
    return evaluateCookTorranceBRDF(normal, view_dir, light_dir, albedo, material.r, material.g) * n_dot_l;
}

float3 calculateDiffuseIBL(float3 irradiance_over_pi, float3 albedo, float metallic)
{
    return irradiance_over_pi * albedo * ((1.0 - kDielectricF0) * (1.0 - metallic));
}

float3 calculateSpecularIBL(float3 filtered_radiance, float2 integrated_brdf, float3 albedo, float metallic)
{
    const float3 f0 = lerp(kDielectricF0, albedo, metallic);
    return filtered_radiance * (f0 * integrated_brdf.x + integrated_brdf.y);
}

#endif
