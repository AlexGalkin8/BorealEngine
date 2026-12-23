#ifndef BOREAL_MESH_MOTION_HLSLI
#define BOREAL_MESH_MOTION_HLSLI

#include "shared/geometry.hlsli"
#include "common/space_transform.hlsli"

#ifndef BOREAL_GPU_MESH_INSTANCES
ConstantBuffer<MotionTransformConstants> gMotionHistory : register(b2);
#endif

float4 getPreviousMeshClipPosition(float3 position, float4 world_position, float4 clip_position, MeshVertexTransform transform)
{
#ifdef BOREAL_GPU_MESH_INSTANCES
    // A transform update retains the old world matrix for one rendered frame.
    const bool use_current_world = transform.transform_frame != gMeshDraw.frame_index;
    const bool has_history = gMeshDraw.history_valid != 0 && (use_current_world || transform.has_history != 0);
    const float4 previous_world_position = use_current_world ? world_position : mul(transform.previous_world, float4(position, 1.0));
    return has_history ? mul(gMeshDraw.previous_view_projection, previous_world_position) : clip_position;
#elif defined(BOREAL_FOLIAGE)
    return gMotionHistory.has_history != 0 ? mul(gMotionHistory.previous_world_view_projection, world_position) : clip_position;
#else
    return gMotionHistory.has_history != 0 ? mul(gMotionHistory.previous_world_view_projection, float4(position, 1.0)) : clip_position;
#endif
}

float2 calculateMotionVector(float4 current_clip_position, float4 previous_clip_position)
{
    if (previous_clip_position.w <= 0.0)
    {
        return float2(0.0, 0.0);
    }

    const float2 current_uv = ndcToUv(perspectiveDivide(current_clip_position).xy);
    const float2 previous_uv = ndcToUv(perspectiveDivide(previous_clip_position).xy);
    return previous_uv - current_uv;
}

#endif // BOREAL_MESH_MOTION_HLSLI
