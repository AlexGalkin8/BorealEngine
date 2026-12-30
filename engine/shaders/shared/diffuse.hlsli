#ifndef BOREAL_DIFFUSE_HLSLI
#define BOREAL_DIFFUSE_HLSLI

#ifdef __cplusplus
#include "types.hlsli"
#include <engine/render/rendersettings.h>

namespace render {
#else
#include "shared/types.hlsli"

typedef uint EScreenSpaceNoisePattern;
#endif

struct SkyBatch
{
    ShaderUint width;
    ShaderUint height;
    ShaderUint rays_per_pixel;
    float sky_intensity;
    ShaderUint first_sample;
    ShaderUint sample_count;
};

struct DiffuseSkyRayConstants
{
    ShaderMatrix inverse_view_projection;
    float trace_distance;
    ShaderUint jitter_rays;
    ShaderUint sample_index;
    ShaderUint padding;
    SkyBatch batch;
};

struct SkyFilterConstants
{
    float near_plane;
    float far_plane;
    ShaderUint filtered;
};

struct GlobalIlluminationConstants
{
    ShaderMatrix inverse_view_projection;
    ShaderMatrix view_projection;
    float near_plane;
    float far_plane;
    EScreenSpaceNoisePattern noise_pattern;
    ShaderUint ray_count;
    float max_trace_distance;
    ShaderUint sequence_frame;
    ShaderUint pyramid_mips;
};

struct TemporalFilterConstants
{
    ShaderMatrix inverse_view_projection;
    ShaderMatrix previous_view_projection;
    float near_plane;
    float far_plane;
    ShaderUint history_valid;
};

struct AdaptiveRayConstants
{
    ShaderUint width;
    ShaderUint height;
    ShaderUint phase;
    ShaderUint use_ssr;
    float near_plane;
    float far_plane;
    ShaderUint ray_count;
};

struct DiffuseScreenTraceConstants
{
    ShaderMatrix view_projection;
    ShaderUint width;
    ShaderUint height;
    ShaderUint ray_count;
    ShaderUint first_ray;
    float near_plane;
    float far_plane;
    float max_distance;
    ShaderUint pyramid_mips;
};

#ifdef __cplusplus
} // namespace render
#endif

#endif // BOREAL_DIFFUSE_HLSLI
