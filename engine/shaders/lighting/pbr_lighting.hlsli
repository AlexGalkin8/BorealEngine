#ifndef BOREAL_PBR_LIGHTING_HLSLI
#define BOREAL_PBR_LIGHTING_HLSLI

#include "lighting/brdf.hlsli"

bool hasValidSpecularReflection(float3 normal, float3 face_normal, float3 view_dir, float min_reflection_cosine)
{
    const float n_dot_v = dot(normal, view_dir);
    const float3 reflection_dir = 2.0 * n_dot_v * normal - view_dir;
    return n_dot_v > 0.0 && dot(face_normal, reflection_dir) >= min_reflection_cosine;
}

float3 correctSpecularNormal(float3 normal, float3 face_normal, float3 view_dir)
{
    const float face_dot_v = dot(face_normal, view_dir);
    if (face_dot_v <= 0.0)
    {
        return normal;
    }

    // The reflection must stay above the geometric surface, even when the shading normal faces the camera.
    const float kReflectionHorizonMargin = 0.01;
    const float min_reflection_cosine = min(0.9 * face_dot_v, kReflectionHorizonMargin);
    if (hasValidSpecularReflection(normal, face_normal, view_dir, min_reflection_cosine))
    {
        return normal;
    }

    // The face normal reflects above the surface. Find a nearby valid normal along the blend toward it.
    const uint kNormalSearchSteps = 6;
    float invalid_weight = 0.0;
    float valid_weight = 1.0;
    float3 corrected_normal = face_normal;
    [loop]
    for (uint step = 0; step < kNormalSearchSteps; ++step)
    {
        const float weight = (invalid_weight + valid_weight) * 0.5;
        const float3 candidate = lerp(normal, face_normal, weight);
        const float3 unit_candidate = candidate * rsqrt(max(dot(candidate, candidate), kMinGeometricNormalLengthSquared));
        if (hasValidSpecularReflection(unit_candidate, face_normal, view_dir, min_reflection_cosine))
        {
            corrected_normal = unit_candidate;
            valid_weight = weight;
        }
        else
        {
            invalid_weight = weight;
        }
    }
    return corrected_normal;
}

float3 calculatePBRLighting(float3 normal, float3 view_dir, float3 light_dir, float3 diffuse_color, float roughness, float3 f0, float n_dot_l,
    out float3 diffuse)
{
    const float3 response = evaluateCookTorranceBRDF(normal, view_dir, light_dir, diffuse_color, roughness, f0, diffuse);
    diffuse *= n_dot_l;
    return response * n_dot_l;
}

float3 calculateDiffuseIBL(float3 irradiance_over_pi, float3 albedo, float diffuse_weight)
{
    return irradiance_over_pi * albedo * diffuse_weight;
}

float3 calculateSpecularIBL(float3 filtered_radiance, float2 integrated_brdf, float3 f0)
{
    return filtered_radiance * (f0 * integrated_brdf.x + integrated_brdf.y);
}

#endif
