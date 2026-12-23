#ifndef BOREAL_GI_LIGHTING_HLSLI
#define BOREAL_GI_LIGHTING_HLSLI

#ifdef __cplusplus
#include "types.hlsli"

namespace render {
#else
#include "shared/types.hlsli"
#endif

struct SoftwareGiLights
{
    ShaderVector3 point_position BOREAL_SHADER_DEFAULT({});
    float point_radius BOREAL_SHADER_DEFAULT(0.0f);
    ShaderVector3 point_gain BOREAL_SHADER_DEFAULT({});
    ShaderUint point_shadows BOREAL_SHADER_DEFAULT(0);
    ShaderVector3 sun_direction BOREAL_SHADER_DEFAULT({});
    ShaderUint sun_shadows BOREAL_SHADER_DEFAULT(0);
    ShaderVector3 sun_gain BOREAL_SHADER_DEFAULT({});
    float sun_trace_distance BOREAL_SHADER_DEFAULT(0.0f);

#ifdef __cplusplus
    bool active() const { return point_radius > 0.0f || sun_direction.lengthSq() > 0.0f; }
    bool operator==(const SoftwareGiLights&) const = default;
#endif
};

struct SoftwareGiLightingConstants
{
    SoftwareGiLights lights;
    ShaderUint padding BOREAL_SHADER_DEFAULT(0);
    ShaderUint ray_count BOREAL_SHADER_DEFAULT(0);
    ShaderUint trace_sun BOREAL_SHADER_DEFAULT(0);
    ShaderUint bounce_index BOREAL_SHADER_DEFAULT(0);
};

struct HitLightingConstants
{
    ShaderUint ray_count;
    ShaderUint cache_mask;
};

#ifdef __cplusplus
} // namespace render
#endif

#endif // BOREAL_GI_LIGHTING_HLSLI
