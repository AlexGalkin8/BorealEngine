#ifndef BOREAL_GPU_MESH_INSTANCES
cbuffer MotionHistory : register(b2)
{
    float4x4 gPreviousWorldViewProjection;
    uint gHasMotionHistory;
}
#endif

float4 getPreviousMeshClipPosition(float3 position, float4 world_position, float4 clip_position, MeshVertexTransform transform)
{
#ifdef BOREAL_GPU_MESH_INSTANCES
    // A transform update retains the old world matrix for one rendered frame.
    const bool use_current_world = transform.transform_frame != gMeshFrameIndex;
    const bool has_history = gMeshHistoryValid != 0 && (use_current_world || transform.has_history != 0);
    const float4 previous_world_position = use_current_world ? world_position : mul(transform.previous_world, float4(position, 1.0));
    return has_history ? mul(gPreviousInstanceViewProjection, previous_world_position) : clip_position;
#elif defined(BOREAL_FOLIAGE)
    return gHasMotionHistory != 0 ? mul(gPreviousWorldViewProjection, world_position) : clip_position;
#else
    return gHasMotionHistory != 0 ? mul(gPreviousWorldViewProjection, float4(position, 1.0)) : clip_position;
#endif
}
