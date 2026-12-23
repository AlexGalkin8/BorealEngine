#ifndef BOREAL_GEOMETRY_HLSLI
#define BOREAL_GEOMETRY_HLSLI

#ifdef __cplusplus
#include "types.hlsli"

namespace render {
#else
#include "shared/types.hlsli"
#endif

struct CameraObjectConstants
{
    ShaderMatrix world;
    ShaderMatrix view_projection;
};

struct MeshDrawConstants
{
    ShaderMatrix view_projection;
    ShaderMatrix previous_view_projection;
    ShaderUint first_instance;
    ShaderUint frame_index;
    ShaderUint history_valid;
};

struct MotionTransformConstants
{
    ShaderMatrix previous_world_view_projection BOREAL_SHADER_DEFAULT({});
    ShaderUint has_history BOREAL_SHADER_DEFAULT(0);
};

#ifdef __cplusplus
} // namespace render
#endif

#endif // BOREAL_GEOMETRY_HLSLI
