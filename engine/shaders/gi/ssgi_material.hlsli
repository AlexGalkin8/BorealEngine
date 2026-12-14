#ifndef BOREAL_SSGI_MATERIAL_HLSLI
#define BOREAL_SSGI_MATERIAL_HLSLI

#include "brdf.hlsli"

float3 calculateSsgiDiffuseReflectance(float3 albedo, float metallic, float4 specular, float occlusion)
{
    // У specular-glossiness часть энергии забирает F0, у metallic-roughness диффузная доля убывает с metallic.
    const float diffuse_weight = specular.a > 0.0
        ? 1.0 - max(specular.r, max(specular.g, specular.b))
        : (1.0 - metallic) * (1.0 - kDielectricF0);
    return albedo * (saturate(diffuse_weight) * saturate(occlusion));
}

#endif
