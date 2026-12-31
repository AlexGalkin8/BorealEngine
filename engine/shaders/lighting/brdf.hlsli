#ifndef BOREAL_BRDF_HLSLI
#define BOREAL_BRDF_HLSLI

#include "common/shader_constants.hlsli"

static const float kDielectricF0 = 0.04;
static const float kMinPbrRoughness = 0.05; // A finite roughness keeps GGX evaluable for mirror-like materials.
static const float kMinSpecularNdotV = 1e-4;
static const float kMinSpecularDenominator = 1e-6;

float3 fresnelSchlick(float3 f0, float v_dot_h)
{
    const float grazing = 1.0 - saturate(v_dot_h);
    const float grazing_squared = grazing * grazing;
    return f0 + (1.0 - f0) * (grazing_squared * grazing_squared * grazing);
}

// Unpolarized reflection from air into a dielectric. Infer the relative IOR per channel from 0 < F0 < 1.
float3 fresnelDielectric(float3 f0, float v_dot_h)
{
    const float3 root_f0 = sqrt(f0);
    const float3 eta = (1.0 + root_f0) / (1.0 - root_f0);
    const float cos_i = saturate(v_dot_h);
    const float3 cos_t = sqrt(saturate(1.0 - (1.0 - cos_i * cos_i) / (eta * eta)));
    const float3 rs = (cos_i - eta * cos_t) / (cos_i + eta * cos_t);
    const float3 rp = (eta * cos_i - cos_t) / (eta * cos_i + cos_t);
    return 0.5 * (rs * rs + rp * rp);
}

// GGX alpha is perceptual roughness squared. Clamp roughness before converting.
float distributionGGX(float n_dot_h, float alpha)
{
    if (n_dot_h <= 0.0)
    {
        return 0.0;
    }

    const float cos_theta = saturate(n_dot_h);
    const float cos_theta_squared = cos_theta * cos_theta;
    const float alpha_squared = alpha * alpha;
    // Keep alpha squared separate so it survives rounding when N dot H is one.
    const float denominator = (1.0 - cos_theta_squared) + alpha_squared * cos_theta_squared;
    return alpha_squared / (kPi * denominator * denominator);
}

// The direct BRDF supplies cosines in (0, 1] and a positive alpha.
float maskingSmithGGX(float cos_theta, float alpha)
{
    const float cos_theta_squared = cos_theta * cos_theta;
    const float alpha_squared = alpha * alpha;
    const float projected_roughness = sqrt(cos_theta_squared + alpha_squared * (1.0 - cos_theta_squared));
    return (2.0 * cos_theta) / (cos_theta + projected_roughness);
}

// Directions are unit vectors pointing away from the surface in world space.
// The caller applies incident radiance, attenuation, and N dot L.
float3 evaluateCookTorranceBRDF(float3 normal, float3 view_dir, float3 light_dir, float3 diffuse_color, float roughness, float3 f0,
    out float3 diffuse, out float pdf_ggx)
{
    diffuse = 0.0;
    pdf_ggx = 0.0;
    // The shading normal can face away at a visible silhouette. Evaluate GGX at a grazing angle there.
    const float n_dot_v = clamp(dot(normal, view_dir), kMinSpecularNdotV, 1.0);
    const float n_dot_l = saturate(dot(normal, light_dir));
    const float3 half_sum = view_dir + light_dir;
    const float half_length_squared = dot(half_sum, half_sum);
    if (n_dot_l == 0.0 || half_length_squared <= kMinHalfVectorLengthSquared)
    {
        return 0.0;
    }

    const float3 half_dir = half_sum * rsqrt(half_length_squared);
    const float clamped_roughness = max(saturate(roughness), kMinPbrRoughness);
    const float alpha = clamped_roughness * clamped_roughness;

    const float distribution = distributionGGX(dot(normal, half_dir), alpha);
    const float mask_view = maskingSmithGGX(n_dot_v, alpha);
    const float geometry = mask_view * maskingSmithGGX(n_dot_l, alpha);
    // Convert the visible GGX half-vector density to the reflected direction PDF.
    pdf_ggx = distribution * mask_view / (4.0 * n_dot_v);
    const float3 fresnel = fresnelSchlick(f0, dot(view_dir, half_dir));
    const float denominator = max(4.0 * n_dot_v * n_dot_l, kMinSpecularDenominator);
    const float3 specular = (distribution * geometry / denominator) * fresnel;
    diffuse = (1.0 - fresnel) * diffuse_color / kPi;
    return diffuse + specular;
}

float3 evaluateCookTorranceBRDF(float3 normal, float3 view_dir, float3 light_dir, float3 diffuse_color, float roughness, float3 f0,
    out float3 diffuse)
{
    float unused_pdf;
    return evaluateCookTorranceBRDF(normal, view_dir, light_dir, diffuse_color, roughness, f0, diffuse, unused_pdf);
}

#endif
