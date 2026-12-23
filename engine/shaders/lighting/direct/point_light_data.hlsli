#ifndef BOREAL_POINT_LIGHT_DATA_HLSLI
#define BOREAL_POINT_LIGHT_DATA_HLSLI

#include "shared/point_light.hlsli"

float pointLightCutoff(float distance_squared, float radius_squared)
{
    return saturate(1.0 - distance_squared / radius_squared);
}

float pointLightAttenuation(float distance_squared, float cutoff)
{
    return cutoff * cutoff / max(distance_squared, 0.01);
}

#endif
