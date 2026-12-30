/*
 * Adapted from Radeon Rays SDK 4.1, top_level_intersector.hlsl,
 * intersector_common.hlsl and transform.hlsl.
 * Copyright (c) 2020 Advanced Micro Devices, Inc. All rights reserved.
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 */
#ifndef RADEON_INTERSECTIONS_HLSLI
#define RADEON_INTERSECTIONS_HLSLI

#include "raytracing/bvh/radeon_bvh_layout.hlsli"
#include "raytracing/raytracing.hlsli"

struct RadeonRaySlabs
{
    float3 inverse_direction;
    bool3 parallel;
};

RadeonRaySlabs makeRaySlabs(float3 direction)
{
    RadeonRaySlabs slabs;
    slabs.parallel = direction == 0.0;
    // Keep offsets in ray-origin space on parallel axes, including rays on a slab boundary.
    slabs.inverse_direction = rcp(select(slabs.parallel, 1.0, direction));
    return slabs;
}

float2 intersectSlabs(float3 near_distances, float3 far_distances, bool3 parallel, float min_t, float max_t)
{
    if (any(parallel))
    {
        // A parallel axis admits the whole ray segment or rejects it outright.
        const bool3 outside = select(near_distances > 0.0, true, far_distances < 0.0);
        near_distances = select(parallel, select(outside, 1.0, min_t), near_distances);
        far_distances = select(parallel, select(outside, -1.0, max_t), far_distances);
    }
    const float exit = min(min(min(far_distances.x, far_distances.y), far_distances.z), max_t);
    const float entry = max(max(max(near_distances.x, near_distances.y), near_distances.z), min_t);
    return float2(entry, exit);
}

float2 intersectBounds(float3 origin, RadeonRaySlabs slabs, float3 bounds_min, float3 bounds_max, float min_t, float max_t)
{
    const float3 t0 = (bounds_min - origin) * slabs.inverse_direction;
    const float3 t1 = (bounds_max - origin) * slabs.inverse_direction;
    return intersectSlabs(min(t0, t1), max(t0, t1), slabs.parallel, min_t, max_t);
}

uint2 intersectChildren(RadeonBvhNode node, RadeonRaySlabs slabs, float3 origin, float min_t, float max_t)
{
    const float2 left = intersectBounds(origin, slabs, node.left_min_or_v0, node.left_max_or_v1, min_t, max_t);
    const float2 right = intersectBounds(origin, slabs, node.right_min_or_v2, node.right_max_or_v3, min_t, max_t);
    const uint left_child = left.x <= left.y ? node.left_child : kRayTracingMiss;
    const uint right_child = right.x <= right.y ? node.right_child : kRayTracingMiss;
    // A missed right box can still have a smaller entry distance. Follow a lone left
    // child directly instead of pushing it and immediately popping it again.
    const bool left_first = right_child == kRayTracingMiss || (left_child != kRayTracingMiss && left.x < right.x);
    return left_first ? uint2(left_child, right_child) : uint2(right_child, left_child);
}

bool intersectTriangle(float3 v0, float3 v1, float3 v2, float3 direction, float3 origin,
    float min_t, inout float closest_t, inout float2 uv)
{
    const float3 edge1 = v1 - v0;
    const float3 edge2 = v2 - v0;
    const float3 s1 = cross(direction, edge2);
    const float inverse_determinant = rcp(dot(s1, edge1));
    const float3 offset = origin - v0;
    const float u = dot(offset, s1) * inverse_determinant;
    // Cluster bounds can admit rays parallel to individual triangles. Reject NaN barycentrics.
    if (!(u >= 0.0 && u <= 1.0))
    {
        return false;
    }
    const float3 s2 = cross(offset, edge1);
    const float v = dot(direction, s2) * inverse_determinant;
    if (!(v >= 0.0 && u + v <= 1.0))
    {
        return false;
    }
    const float t = dot(edge2, s2) * inverse_determinant;
    if (!(t >= min_t && t <= closest_t))
    {
        return false;
    }
    closest_t = t;
    uv = float2(u, v);
    return true;
}

bool intersectTriangle(RadeonBvhNode node, float3 direction, float3 origin, float min_t, inout float closest_t, inout float2 uv)
{
    return intersectTriangle(node.left_min_or_v0, node.left_max_or_v1, node.right_min_or_v2, direction, origin, min_t, closest_t, uv);
}

#endif
