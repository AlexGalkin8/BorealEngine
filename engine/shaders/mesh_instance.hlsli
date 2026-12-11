#ifndef BOREAL_MESH_INSTANCE_HLSLI
#define BOREAL_MESH_INSTANCE_HLSLI

struct MeshInstance
{
    float4x4 world;
    float4x4 previous_world;
    uint has_history;
    uint transform_frame;
    float3 bounds_center;
    float3 bounds_half_extents;
};

#endif
