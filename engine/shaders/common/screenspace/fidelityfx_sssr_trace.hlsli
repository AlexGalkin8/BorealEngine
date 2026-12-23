/**********************************************************************
Copyright (c) 2021 Advanced Micro Devices, Inc. All rights reserved.
Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:
The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.
THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.
********************************************************************/

#ifndef BOREAL_FIDELITYFX_SSSR_TRACE_HLSLI
#define BOREAL_FIDELITYFX_SSSR_TRACE_HLSLI

#include "common/screenspace/screen_space_trace.hlsli"

// Adapted from FidelityFX-SSSR/ffx-sssr/ffx_sssr.h, FFX_SSSR_HierarchicalRaymarch.
// Bound traversal to a finite world-space segment and use exact (including odd) mip dimensions.
static const float kSssrFloatMax = 3.402823466e+38;
static const uint kSssrMaxIntersections = 128;

float getSssrTileExit(float3 origin, float3 direction, float3 inv_direction, float2 position, float2 resolution, float2 uv_offset)
{
    const float2 floor_offset = select(direction.xy < 0.0, 0.0, 1.0);
    const float2 boundary = (floor(position * resolution) + floor_offset) / resolution + uv_offset;
    const float2 t = (boundary - origin.xy) * inv_direction.xy;
    return min(direction.x != 0.0 ? t.x : kSssrFloatMax, direction.y != 0.0 ? t.y : kSssrFloatMax);
}

bool traceFidelityFxSssr(Texture2D<float> pyramid, ScreenSpaceTraceView view, uint mip_count,
    float3 world_origin, float3 world_direction, float max_distance, out ScreenSpaceHit hit)
{
    hit = (ScreenSpaceHit)0;
    const float4 origin_clip = mul(view.view_projection, float4(world_origin, 1.0));
    float4 end_clip = mul(view.view_projection, float4(world_origin + world_direction * max_distance, 1.0));
    if (origin_clip.w <= view.near_plane || origin_clip.w >= view.far_plane)
    {
        return false;
    }
    // Clip the endpoint to the near/far planes before performing the perspective divide.
    if (end_clip.w < view.near_plane || end_clip.w > view.far_plane)
    {
        const float clipped_w = clamp(end_clip.w, view.near_plane, view.far_plane);
        const float fraction = (clipped_w - origin_clip.w) / (end_clip.w - origin_clip.w);
        max_distance *= fraction;
        end_clip = lerp(origin_clip, end_clip, fraction);
    }
    const float3 a = perspectiveDivide(origin_clip);
    const float3 b = perspectiveDivide(end_clip);
    const float3 origin = float3(ndcToUv(a.xy), a.z);
    const float3 direction = float3(ndcToUv(b.xy), b.z) - origin;
    if (any(origin.xy < 0.0) || any(origin.xy >= 1.0) || all(abs(direction.xy) < 1e-8))
    {
        return false;
    }

    const uint2 full_size = uint2(view.dimensions);
    const float3 inv_direction = select(direction != 0.0, rcp(direction), kSssrFloatMax);
    const float2 uv_offset = select(direction.xy < 0.0, -0.005, 0.005) / view.dimensions;
    const float origin_depth = pyramid.Load(int3(int2(origin.xy * view.dimensions), 0));
    if (origin_depth >= 1.0 || origin.z >= origin_depth)
    {
        return false;
    }
    // Skip the receiver texel before traversing the depth hierarchy.
    float current_t = getSssrTileExit(origin, direction, inv_direction, origin.xy, view.dimensions, uv_offset);
    int mip = 0;
    for (uint i = 0; i < kSssrMaxIntersections; ++i)
    {
        const float3 position = origin + current_t * direction;
        if (current_t < 0.0 || current_t > 1.0 || any(position.xy < 0.0) || any(position.xy >= 1.0))
        {
            return false;
        }
        const float2 resolution = float2(max(full_size >> uint(mip), 1u));
        const uint2 cell = min(uint2(position.xy * resolution), uint2(resolution) - 1u);
        const float surface_z = pyramid.Load(int3(cell, mip));
        const bool above_surface = position.z < surface_z;
        const float tile_exit = getSssrTileExit(origin, direction, inv_direction, position.xy, resolution, uv_offset);
        // Only rays travelling deeper can cross the depth plane inside the current cell.
        const float surface_t = direction.z > 0.0 ? (surface_z - origin.z) * inv_direction.z : kSssrFloatMax;
        const float next_t = min(tile_exit, surface_t);
        const bool skipped_tile = above_surface && asuint(next_t) != asuint(surface_t);
        if (above_surface)
        {
            current_t = max(current_t, next_t);
        }
        if (skipped_tile)
        {
            mip = min(mip + 1, int(mip_count) - 1);
        }
        else if (mip > 0)
        {
            --mip;
        }
        else
        {
            const float3 candidate = origin + current_t * direction;
            if (current_t > 1.0 || any(candidate.xy < 0.0) || any(candidate.xy >= 1.0) || surface_z >= 1.0)
            {
                return false;
            }
            // Perspective-correct conversion from screen segment fraction to world ray distance.
            const float denominator = lerp(end_clip.w, origin_clip.w, current_t);
            hit.uv = candidate.xy;
            hit.distance = max_distance * (current_t * origin_clip.w / denominator);
            const float candidate_depth = pyramid.Load(int3(int2(candidate.xy * view.dimensions), 0));
            hit.depth_delta = linearizeDepth(candidate.z, view.near_plane, view.far_plane) -
                linearizeDepth(candidate_depth, view.near_plane, view.far_plane);
            return candidate_depth < 1.0 && hit.distance > 0.0 && hit.depth_delta >= -0.001;
        }
    }
    return false;
}

#endif
