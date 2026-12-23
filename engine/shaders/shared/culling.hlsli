#ifndef BOREAL_CULLING_HLSLI
#define BOREAL_CULLING_HLSLI

#ifdef __cplusplus
#include "types.hlsli"
#include <array>

namespace render {

using GpuCullingFrustum = std::array<ShaderVector4, 6>;
#else
#include "shared/types.hlsli"

typedef float4 GpuCullingFrustum[6];
#endif

struct MeshLodView
{
    ShaderVector4 depth_row;
    float projection_scale;
    float near_plane;
};

struct GpuCullingConstants
{
    GpuCullingFrustum frustum;
    ShaderUint candidate_count;
};

struct ScatterConstants
{
    ShaderUint byte_offset;
    ShaderUint count;
    ShaderUint frame_index;
};

struct CullingConstants
{
    GpuCullingFrustum frustum;
    ShaderMatrix view_projection;
    ShaderUint opaque_group_count;
    ShaderUint opaque_count;
    ShaderUint batch_count;
    ShaderUint translucent_count;
    MeshLodView lod_view;
    ShaderUint occlusion_width;
    ShaderUint occlusion_height;
    ShaderUint occlusion_mips;
};

struct DepthSortConstants
{
    ShaderVector3 view_forward;
    ShaderUint merge_width;
    ShaderUint source_offset;
    ShaderUint destination_offset;
    ShaderUint work_offset;
};

static const ShaderUint kMeshCullingGroupSize = 64;

// World-space bounds use half-extents so the frustum test needs no min/max conversion.
struct GpuCullingAABB
{
    ShaderVector3 center BOREAL_SHADER_DEFAULT({});
    ShaderVector3 half_extents BOREAL_SHADER_DEFAULT({});
};

struct MeshInstance
{
    ShaderMatrix world;
    ShaderMatrix previous_world;
    ShaderUint has_history;
    ShaderUint transform_frame;
    GpuCullingAABB bounds;
};

struct BatchWork
{
    ShaderUint first_instance;
    ShaderUint instance_count;
    ShaderUint batch_instance_offset;
    ShaderUint batch_index;
    ShaderUint lod_count;
};

struct MeshLodRange
{
    ShaderUint first_index BOREAL_SHADER_DEFAULT(0);
    ShaderUint index_count BOREAL_SHADER_DEFAULT(0);
    float error BOREAL_SHADER_DEFAULT(0.0f);
};

struct BatchLod
{
    MeshLodRange geometry;
    ShaderUint first_visible_instance;
};

struct ScatterTransform
{
    ShaderUint instance;
    ShaderMatrix world;
    GpuCullingAABB local_bounds;
};

#ifdef __cplusplus
} // namespace render
#endif

#endif // BOREAL_CULLING_HLSLI
