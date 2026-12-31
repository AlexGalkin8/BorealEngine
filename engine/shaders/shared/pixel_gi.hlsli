#ifndef BOREAL_PIXEL_GI_HLSLI
#define BOREAL_PIXEL_GI_HLSLI

#ifdef __cplusplus
#include "shadows.hlsli"
#include "gi_lighting.hlsli"

namespace render::pixelgi {
#else
#include "shared/shadows.hlsli"
#include "shared/gi_lighting.hlsli"
#endif

struct FrameConstants
{
    ShaderMatrix inverse_view_projection;
    ShaderMatrix view_projection;
    ShaderMatrix previous_view_projection;
    ShaderUint width;
    ShaderUint height;
    ShaderUint sample_offset;
    ShaderUint history_sample_limit;
    float distance;
    ShaderUint sample_count;
    // Split across two cbuffer registers, starting at byte 216.
    float camera_x;
    float camera_y;
    float camera_z;
    ShaderUint specular_anti_aliasing;
    ShaderUint use_ssr_fallback;
};

struct PixelLightingConstants
{
    SoftwareGiLightingConstants lighting;
    ShaderUint pixel_count;
    ShaderUint accumulate;
    ShaderUint denoiser;
    float view_depth_offset;
    ShaderFloat3 view_depth_direction;
    float sky_intensity;
    ShaderUint trace_width;
    ShaderUint trace_height;
    ShaderUint use_ssr_fallback;
    ShaderUint use_screen_hits;
    ShaderUint hit_cache_mask;
    ShaderUint share_bounce_paths;
    ShaderUint brdf_bounces;
    float specular_sky_intensity;
    ShaderUint screen_hit_offset;
    ShaderUint defer_screen_lighting;
};

struct BounceLightingConstants
{
    SoftwareGiLightingConstants lighting;
    float sky_intensity;
    ShaderUint merge_sky;
    ShaderUint terminal_bounce;
    ShaderUint brdf_bounces;
    ShaderUint cached_sky;
    ShaderUint pixel_count;
    ShaderUint sample_offset;
};

// A cosine sample uses 1..2^20 (zero is GGX). Only the owner needs its one-based probe for publication.
// A follower stores a batch-local path index instead. Its owner is read only after generation has finished.
static const ShaderUint kBrdfSampleBits = 21u;
static const ShaderUint kBrdfSampleMask = (1u << kBrdfSampleBits) - 1u;
static const ShaderUint kBrdfFollowerBit = 0x80000000u;

inline ShaderUint packBrdfSample(ShaderUint code, ShaderUint probe)
{
    return code | (probe << kBrdfSampleBits);
}

inline ShaderUint brdfSampleSource(ShaderUint record, ShaderUint index)
{
    return (record & kBrdfFollowerBit) != 0u ? record & ~kBrdfFollowerBit : index;
}

struct BounceRayConstants
{
    ShaderUint pixel_count;
    ShaderUint ray_count;
    ShaderUint sample_offset;
    ShaderUint bounce_index;
    ShaderUint hit_cache_mask;
    float pixel_cone_spread;
    ShaderUint share_paths;
    float trace_distance;
};

struct SunShadowConstants
{
    ShaderVector3 sun_direction;
    ShaderUint ray_count;
    float sun_trace_distance;
    ShaderUint depth_coverage_mask;
    ShaderUint2 padding;
    DirectionalShadowSamplingConstants sampling;
};

struct ResolveConstants
{
    float near_plane;
    float far_plane;
    ShaderUint reblur;
};

struct SkyBounceRayConstants
{
    ShaderUint pixel_count;
    ShaderUint first_hit;
    ShaderUint hit_count;
    ShaderUint primary_sample_offset;
    ShaderUint sky_sample_count;
    float trace_distance;
    ShaderUint bounce_index;
    ShaderUint cache_batch;
    ShaderUint cache_mask;
    ShaderUint terminal_sky;
    ShaderUint specular;
    float sky_intensity;
};

#ifdef __cplusplus
} // namespace render::pixelgi
#endif

#endif // BOREAL_PIXEL_GI_HLSLI
