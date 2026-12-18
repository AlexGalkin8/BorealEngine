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

#include "gi/radeon_bvh_layout.hlsli"
#include "gi/software_gi_common.hlsli"

float signedEpsilon(float direction)
{
    return direction < 0.0 ? -1e-5 : 1e-5;
}

float3 inverseRayDirection(float3 direction)
{
    return float3(
        1.0 / (abs(direction.x) > 1e-5 ? direction.x : signedEpsilon(direction.x)),
        1.0 / (abs(direction.y) > 1e-5 ? direction.y : signedEpsilon(direction.y)),
        1.0 / (abs(direction.z) > 1e-5 ? direction.z : signedEpsilon(direction.z)));
}

float2 intersectBounds(float3 origin, float3 inverse_direction, float3 bounds_min, float3 bounds_max, float min_t, float max_t)
{
    const float3 offset = -origin * inverse_direction;
    const float3 far_values = bounds_max * inverse_direction + offset;
    const float3 near_values = bounds_min * inverse_direction + offset;
    const float3 far_distances = max(far_values, near_values);
    const float3 near_distances = min(far_values, near_values);
    const float exit = min(min(min(far_distances.x, far_distances.y), far_distances.z), max_t);
    const float entry = max(max(max(near_distances.x, near_distances.y), near_distances.z), min_t);
    return float2(entry, exit);
}

uint2 intersectChildren(RadeonBvhNode node, float3 inverse_direction, float3 origin, float min_t, float max_t)
{
    const float2 left = intersectBounds(origin, inverse_direction, node.left_min_or_v0, node.left_max_or_v1, min_t, max_t);
    const float2 right = intersectBounds(origin, inverse_direction, node.right_min_or_v2, node.right_max_or_v3, min_t, max_t);
    const uint left_child = left.x <= left.y ? node.left_child : kSoftwareGiMiss;
    const uint right_child = right.x <= right.y ? node.right_child : kSoftwareGiMiss;
    return left.x < right.x && left_child != kSoftwareGiMiss ? uint2(left_child, right_child) : uint2(right_child, left_child);
}

bool intersectTriangle(RadeonBvhNode node, float3 direction, float3 origin, float min_t, inout float closest_t, inout float2 uv)
{
    const float3 edge1 = node.left_max_or_v1 - node.left_min_or_v0;
    const float3 edge2 = node.right_min_or_v2 - node.left_min_or_v0;
    const float3 s1 = cross(direction, edge2);
    const float inverse_determinant = rcp(dot(s1, edge1));
    const float3 offset = origin - node.left_min_or_v0;
    const float u = dot(offset, s1) * inverse_determinant;
    if (u < 0.0 || u > 1.0)
    {
        return false;
    }
    const float3 s2 = cross(offset, edge1);
    const float v = dot(direction, s2) * inverse_determinant;
    if (v < 0.0 || u + v > 1.0)
    {
        return false;
    }
    const float t = dot(edge2, s2) * inverse_determinant;
    if (t < min_t || t > closest_t)
    {
        return false;
    }
    closest_t = t;
    uv = float2(u, v);
    return true;
}

#endif
