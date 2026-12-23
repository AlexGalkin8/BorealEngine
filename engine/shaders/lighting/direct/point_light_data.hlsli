#ifndef BOREAL_POINT_LIGHT_DATA_HLSLI
#define BOREAL_POINT_LIGHT_DATA_HLSLI

static const uint kPointLightTileSize = 32;
static const uint kPointLightMaskBits = 32;

struct PointLight
{
    float3 position;
    float radius;
    float3 light_gain;
    uint casts_shadows;
};

float pointLightCutoff(float distance_squared, float radius_squared)
{
    return saturate(1.0 - distance_squared / radius_squared);
}

float pointLightAttenuation(float distance_squared, float cutoff)
{
    return cutoff * cutoff / max(distance_squared, 0.01);
}

#endif
