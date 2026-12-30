#ifndef BOREAL_RAY_HIT_REMAP_HLSLI
#define BOREAL_RAY_HIT_REMAP_HLSLI

#include "raytracing/raytracing.hlsli"

// Shared wide traversal converts its final hit before storing it. The SDK returns
// instance-local hits and uses the same conversion in a separate dispatch.
RayTracingHit remapSceneHit(RayTracingHit hit, StructuredBuffer<RayTracingInstanceHitRemap> instances,
    StructuredBuffer<uint> primitives, uint instance_count, uint primitive_count)
{
    if (hit.instance >= instance_count)
    {
        hit.instance = kRayTracingMiss;
        return hit;
    }
    const RayTracingInstanceHitRemap remap = instances[hit.instance];
    if (hit.primitive_index >= remap.triangle_count)
    {
        hit.instance = kRayTracingMiss;
        return hit;
    }

    // Spatial partitions index a lookup table. Other instances use a contiguous range.
    const uint primitive = remap.first_triangle + hit.primitive_index;
    if (primitive < remap.first_triangle)
    {
        hit.instance = kRayTracingMiss;
        return hit;
    }
    if (remap.uses_primitive_remap != 0)
    {
        if (primitive >= primitive_count)
        {
            hit.instance = kRayTracingMiss;
            return hit;
        }
        hit.primitive_index = primitives[primitive];
    }
    else
    {
        hit.primitive_index = primitive;
    }
    // The world-space surface buffer reverses mirrored triangle winding.
    if (remap.mirrored != 0) hit.uv = hit.uv.yx;
    hit.instance = 0;
    return hit;
}

#endif
