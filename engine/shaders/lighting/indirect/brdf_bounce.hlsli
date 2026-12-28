#ifndef BOREAL_BRDF_BOUNCE_HLSLI
#define BOREAL_BRDF_BOUNCE_HLSLI

#include "lighting/ggx_sampling.hlsli"
#include "lighting/pbr_lighting.hlsli"

float brdfSpecularProbability(HitMaterial material, float n_dot_v)
{
    const float3 fresnel = fresnelSchlick(material.f0, n_dot_v);
    const float3 luma = float3(0.2126, 0.7152, 0.0722);
    const float specular = dot(fresnel, luma);
    const float diffuse = dot(material.diffuse_color * (1.0 - fresnel), luma);
    return !any(material.diffuse_color > 0.0) ? 1.0 : clamp(specular / max(diffuse + specular, 1e-6), 0.05, 0.95);
}

// Only the cosine proposal is shared. Its PDF must use the same normal as the ray generator.
// A cached sample carries incident light, never the BRDF evaluated for another view.
float3 brdfSampleWeight(HitMaterial material, float3 view, float3 normal, float3 geometric_normal, float3 proposal_normal,
    float3 direction, float probability)
{
    const float n_dot_v = clamp(dot(normal, view), kMinSpecularNdotV, 1.0);
    const float roughness = max(material.roughness, kMinPbrRoughness);
    const float alpha = roughness * roughness;
    const float n_dot_l = saturate(dot(normal, direction));
    const float3 half_sum = view + direction;
    const float half_length_squared = dot(half_sum, half_sum);
    if (dot(geometric_normal, direction) <= 0.0 || n_dot_l <= 0.0 || half_length_squared <= kMinHalfVectorLengthSquared)
    {
        return 0.0;
    }

    // Convert the visible GGX half-vector density to a reflected-direction PDF.
    const float n_dot_h = dot(normal, half_sum * rsqrt(half_length_squared));
    const float pdf_ggx = distributionGGX(n_dot_h, alpha) * maskingSmithGGX(n_dot_v, alpha) / (4.0 * n_dot_v);
    const float pdf = lerp(saturate(dot(proposal_normal, direction)) / kPi, pdf_ggx, probability);
    float3 diffuse_brdf;
    const float3 brdf = evaluateCookTorranceBRDF(normal, view, direction, material.diffuse_color, roughness, material.f0, diffuse_brdf);
    return pdf > 0.0 ? brdf * (n_dot_l / pdf) : 0.0;
}

float3 sampleBrdfDirection(float3 view, float3 normal, float3 proposal_normal, float roughness,
    float2 xi, float probability, float2 cosine_sample)
{
    if (xi.x >= probability)
    {
        return generateDiffuseRay(0.0, proposal_normal, proposal_normal, cosine_sample, 0.0, 1.0).direction;
    }
    xi.x /= probability;
    float3 tangent, bitangent;
    buildOrthonormalBasis(normal, tangent, bitangent);
    const float3 local_view = float3(dot(view, tangent), dot(view, bitangent), dot(view, normal));
    const float clamped = max(roughness, kMinPbrRoughness);
    const float3 h = sampleVisibleGgxNormal(local_view, clamped * clamped, xi);
    return reflect(-view, h.x * tangent + h.y * bitangent + h.z * normal);
}

// Two 10-bit uniform variates plus one. Zero marks a private GGX path.
// With the visibility bits this still round-trips exactly through a float32 cache entry.
float2 decodeCosineSample(uint code)
{
    const uint bits = code - 1u;
    return (float2(bits & 1023u, bits >> 10) + 0.5) / 1024.0;
}

#endif // BOREAL_BRDF_BOUNCE_HLSLI
