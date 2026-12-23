#ifndef BOREAL_LIGHT_RESPONSE_HLSLI
#define BOREAL_LIGHT_RESPONSE_HLSLI

#include "lighting/blinn_phong_lighting.hlsli"
#include "lighting/diffuse_lighting.hlsli"
#include "lighting/pbr_lighting.hlsli"

// Match render::ELightingModel.
static const uint kLightingDiffuse = 0;
static const uint kLightingBlinnPhong = 1;
static const uint kLightingPBR = 2;

float3 evaluateLightResponse(uint lighting_model, float3 normal, float3 view_dir, float3 light_dir,
    float3 albedo, float3 diffuse_color, float roughness, float3 f0, float3 incident_radiance, out float3 diffuse)
{
    diffuse = 0.0;
    const float n_dot_l = saturate(dot(normal, light_dir));
    if (n_dot_l == 0.0)
    {
        return 0.0;
    }

    float3 response;
    switch (lighting_model)
    {
    case kLightingBlinnPhong:
        response = calculateBlinnPhongLighting(normal, view_dir, light_dir, albedo, n_dot_l, diffuse);
        break;
    case kLightingPBR:
        response = calculatePBRLighting(normal, view_dir, light_dir, diffuse_color, roughness, f0, n_dot_l, diffuse);
        break;
    default:
        diffuse = calculateDiffuseLighting(albedo, n_dot_l);
        response = diffuse;
        break;
    }
    diffuse *= incident_radiance;
    return incident_radiance * response;
}

#endif // BOREAL_LIGHT_RESPONSE_HLSLI
