#ifndef BOREAL_SHADOWS_HLSLI
#define BOREAL_SHADOWS_HLSLI

#ifdef __cplusplus
#include "types.hlsli"

namespace render {
#else
#include "shared/types.hlsli"
#endif

static const ShaderUint kDirectionalShadowCascadeCount = 3;
// Each mask row stores one bit per column of a cascade's 32x32 light-space grid.
static const ShaderUint kReceiverTiles = 32;

#ifdef __cplusplus
using ProjectionRows = ShaderVector4[kDirectionalShadowCascadeCount][3];
#else
typedef float4 ProjectionRows[kDirectionalShadowCascadeCount * 3];
#endif

struct DirectionalShadowSamplingConstants
{
    ProjectionRows light_projection_rows;
    ShaderVector4 split_depths_and_blend;
    ShaderVector4 depth_biases_and_normal_bias;
    float camera_near;
    float camera_far;
    // Negative selects a single comparison, zero selects PCF and positive selects PCSS.
    float light_angular_radius_tangent;
};

struct CascadeCullConstants
{
    ShaderUint upload_offset;
    ShaderUint candidate_count;
    ShaderUint argument_count;
    ShaderUint reset_counts;
    ShaderUint use_receiver_mask;
    float far_lod_error;
};

struct ShadowResolveConstants
{
    ShaderMatrix inverse_view_projection;
    DirectionalShadowSamplingConstants sampling;
};

struct TranslucentReceiverConstants
{
    ShaderVector4 view_depth_row;
    ShaderUint instance_begin;
    ShaderUint instance_count;
    ShaderUint2 padding;
    DirectionalShadowSamplingConstants sampling;
};

#ifdef __cplusplus
} // namespace render
#endif

#endif // BOREAL_SHADOWS_HLSLI
