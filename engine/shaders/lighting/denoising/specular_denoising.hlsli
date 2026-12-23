#ifndef BOREAL_SPECULAR_DENOISING_HLSLI
#define BOREAL_SPECULAR_DENOISING_HLSLI

#include "lighting/brdf.hlsli"
#include "lighting/denoising/reblur_distance.hlsli"

float3 getSpecularDenoiserModulation(float3 integrated_response)
{
    // The preintegrated GGX response keeps receiver material changes out of the filtered signal.
    return max(integrated_response, 0.01);
}

float normalizeReblurSpecularHitDistance(float distance, float view_z, float roughness)
{
    // Match REBLUR's default hit-distance parameters { 3, 0.1, 20 } and its specular roughness curve.
    const float specular_curve = (1.0 - exp2(-200.0 * roughness * roughness)) * sqrt(saturate(roughness));
    return saturate(distance / (reblurDistanceRange(view_z) * lerp(20.0, 1.0, specular_curve)));
}

#endif
