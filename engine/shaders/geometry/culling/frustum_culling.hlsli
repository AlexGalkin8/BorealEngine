#ifndef BOREAL_FRUSTUM_CULLING_HLSLI
#define BOREAL_FRUSTUM_CULLING_HLSLI

#include "shared/culling.hlsli"

typedef GpuCullingAABB CullingAABB;

bool isVisible(CullingAABB bounds, float4 frustum_planes[6])
{
    [unroll]
    for (uint plane_index = 0; plane_index < 6; ++plane_index)
    {
        const float4 plane = frustum_planes[plane_index];
        const float center_distance = dot(plane.xyz, bounds.center) + plane.w;
        const float projected_extent = dot(abs(plane.xyz), bounds.half_extents);

        // Reject only when the box's furthest point toward the inside is outside the plane.
        if (center_distance + projected_extent < 0.0)
        {
            return false;
        }
    }

    return true;
}

#endif
