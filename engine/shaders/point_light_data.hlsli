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

#endif
