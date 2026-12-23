#ifndef BOREAL_POINT_LIGHT_HLSLI
#define BOREAL_POINT_LIGHT_HLSLI

#ifdef __cplusplus
#include "types.hlsli"

namespace render {
#else
#include "shared/types.hlsli"
#endif

static const ShaderUint kPointLightTileSize = 32;
static const ShaderUint kPointLightMaskBits = 32;

struct PointLightConstants
{
    ShaderFloat3 position;
    float radius;
    ShaderFloat3 light_gain;
    ShaderUint casts_shadows;
};

struct PointLightSortConstants
{
    ShaderVector3 eye;
    ShaderUint count;
};

struct PointLightCullingConstants
{
    ShaderMatrix view;
    ShaderVector3 camera_position;
    float near_plane;
    ShaderVector4 projection_scale_offset;
    ShaderUint2 dimensions;
    ShaderUint2 tile_dimensions;
    ShaderUint light_count;
    float far_plane;
};

#ifdef __cplusplus
static_assert(sizeof(PointLightConstants) == 32);

} // namespace render
#endif

#endif // BOREAL_POINT_LIGHT_HLSLI
