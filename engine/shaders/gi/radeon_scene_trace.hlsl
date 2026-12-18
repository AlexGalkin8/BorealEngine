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
#include "gi/radeon_intersections.hlsli"

// Radeon Rays 4.1 DX12 inverse/forward instance transforms.
struct RadeonTransform
{
    float4 row0;
    float4 row1;
    float4 row2;
};

cbuffer SceneTraceConstants : register(b0)
{
    uint gRayCount;
    uint gFirstWorldInstance;
#ifdef RAY_TRACE_PACKED
    uint gTopNodeCount;
    uint gRootNode;
#endif
}

#ifdef RAY_TRACE_PACKED
StructuredBuffer<RadeonBvhNode> gPackedNodes : register(t0);
StructuredBuffer<uint> gInstanceRoots : register(t1);
#else
RWStructuredBuffer<RadeonBvhNode> gTopNodes : register(u0);
StructuredBuffer<RadeonBvhNode> gBottomNodes[] : register(t0);
#endif
RWStructuredBuffer<RadeonTransform> gTransforms : register(u1);
RWStructuredBuffer<uint> gActiveRayCount : register(u2);
RWStructuredBuffer<SoftwareGiRay> gRays : register(u3);
#ifdef RAY_TRACE_ANY
RWStructuredBuffer<uint> gHits : register(u4);
#else
RWStructuredBuffer<SoftwareGiHit> gHits : register(u4);
#endif
RWStructuredBuffer<uint> gStack : register(u5);

static const uint kGroupSize = 128;
static const uint kLocalStackSize = 16;
static const uint kStackSize = 64;
static const uint kTopLevelSentinel = 0xfffffffe;
groupshared uint gLocalStack[kLocalStackSize * kGroupSize];

void pushStack(uint node, inout uint local_pointer, uint local_begin, inout uint global_pointer)
{
    if (local_pointer - local_begin >= kLocalStackSize)
    {
        for (uint i = 1; i < kLocalStackSize; ++i)
        {
            gStack[global_pointer + i] = gLocalStack[local_begin + i];
        }
        global_pointer += kLocalStackSize;
        local_pointer = local_begin + 1;
    }
    gLocalStack[local_pointer++] = node;
}

uint popStack(inout uint local_pointer, uint local_begin, inout uint global_pointer, uint global_begin)
{
    uint node = gLocalStack[--local_pointer];
    if (node == kSoftwareGiMiss && global_pointer > global_begin)
    {
        global_pointer -= kLocalStackSize;
        for (uint i = 1; i < kLocalStackSize; ++i)
        {
            gLocalStack[local_begin + i] = gStack[global_pointer + i];
        }
        local_pointer = local_begin + kLocalStackSize;
        node = gLocalStack[--local_pointer];
    }
    return node;
}

void writeMiss(uint ray_index)
{
#ifdef RAY_TRACE_ANY
    gHits[ray_index] = kSoftwareGiMiss;
#else
    gHits[ray_index].instance = kSoftwareGiMiss;
#endif
}

[numthreads(kGroupSize, 1, 1)]
void computeShader(uint3 id : SV_DispatchThreadID, uint3 local_id : SV_GroupThreadID)
{
    const uint ray_index = id.x;
#ifdef RAY_TRACE_INDIRECT
    const uint ray_count = gActiveRayCount[0];
#else
    const uint ray_count = gRayCount;
#endif
    if (ray_index >= ray_count)
    {
        return;
    }
    float max_t = gRays[ray_index].max_t;
    if (max_t <= 0.0)
    {
        writeMiss(ray_index);
        return;
    }
    const uint global_begin = kStackSize * ray_index;
    uint global_pointer = global_begin;
    const uint local_begin = kLocalStackSize * local_id.x;
    uint local_pointer = local_begin;
    gLocalStack[local_pointer++] = kSoftwareGiMiss;
    float3 origin = gRays[ray_index].origin;
    float3 direction = gRays[ray_index].direction;
    const float min_t = gRays[ray_index].min_t;
    float3 inverse_direction = inverseRayDirection(direction);
    float2 uv = 0.0;
    uint current_instance = kSoftwareGiMiss;
#ifndef RAY_TRACE_ANY
    uint closest_instance = kSoftwareGiMiss;
    uint closest_primitive = kSoftwareGiMiss;
#endif
#ifdef RAY_TRACE_PACKED
    uint node_index = gRootNode;
#else
    uint node_index = 0;
#endif

    while (node_index != kSoftwareGiMiss)
    {
#ifdef RAY_TRACE_PACKED
        const RadeonBvhNode node = gPackedNodes[node_index];
#else
        RadeonBvhNode node;
        if (current_instance == kSoftwareGiMiss)
        {
            node = gTopNodes[node_index];
        }
        else
        {
            node = gBottomNodes[NonUniformResourceIndex(current_instance)][node_index];
        }
#endif
        if (node.left_child != kSoftwareGiMiss)
        {
            const uint2 children = intersectChildren(node, inverse_direction, origin, min_t, max_t);
            if (children.y != kSoftwareGiMiss)
            {
                pushStack(children.y, local_pointer, local_begin, global_pointer);
            }
            if (children.x != kSoftwareGiMiss)
            {
                node_index = children.x;
                continue;
            }
        }
#if !defined(RAY_TRACE_PACKED) || !defined(RAY_TRACE_WORLD_SPACE_ONLY)
#ifdef RAY_TRACE_PACKED
        else if (node_index < gTopNodeCount)
#else
        else if (current_instance == kSoftwareGiMiss)
#endif
        {
            current_instance = node.right_child;
            pushStack(kTopLevelSentinel, local_pointer, local_begin, global_pointer);
#ifdef RAY_TRACE_PACKED
            node_index = gInstanceRoots[current_instance];
#else
            node_index = 0;
#endif
#ifndef RAY_TRACE_WORLD_SPACE_ONLY
            if (current_instance < gFirstWorldInstance)
            {
                const RadeonTransform transform = gTransforms[2 * current_instance];
                origin = float3(dot(origin, transform.row0.xyz) + transform.row0.w,
                    dot(origin, transform.row1.xyz) + transform.row1.w,
                    dot(origin, transform.row2.xyz) + transform.row2.w);
                direction = float3(dot(direction, transform.row0.xyz),
                    dot(direction, transform.row1.xyz), dot(direction, transform.row2.xyz));
                inverse_direction = inverseRayDirection(direction);
            }
#endif
            continue;
        }
#endif
        else if (intersectTriangle(node, direction, origin, min_t, max_t, uv))
        {
#ifdef RAY_TRACE_PACKED
            const uint hit_instance = current_instance == kSoftwareGiMiss ? node.unused0 : current_instance;
#else
            const uint hit_instance = current_instance;
#endif
#ifdef RAY_TRACE_ANY
            gHits[ray_index] = hit_instance;
            return;
#else
            closest_instance = hit_instance;
            closest_primitive = node.right_child;
#endif
        }
        node_index = popStack(local_pointer, local_begin, global_pointer, global_begin);
#if !defined(RAY_TRACE_PACKED) || !defined(RAY_TRACE_WORLD_SPACE_ONLY)
        if (node_index == kTopLevelSentinel)
        {
            node_index = popStack(local_pointer, local_begin, global_pointer, global_begin);
#ifndef RAY_TRACE_WORLD_SPACE_ONLY
            if (current_instance < gFirstWorldInstance)
            {
                origin = gRays[ray_index].origin;
                direction = gRays[ray_index].direction;
                inverse_direction = inverseRayDirection(direction);
            }
#endif
            current_instance = kSoftwareGiMiss;
        }
#endif
    }
#ifndef RAY_TRACE_ANY
    if (closest_instance != kSoftwareGiMiss)
    {
        SoftwareGiHit hit;
        hit.uv = uv;
        hit.instance = closest_instance;
        hit.primitive_index = closest_primitive;
        gHits[ray_index] = hit;
        return;
    }
#endif
    writeMiss(ray_index);
}
