#include "shared/ray_traversal.hlsli"
#include "raytracing/traversal/radeon_intersections.hlsli"
#include "raytracing/bvh/radeon_wide_bvh.hlsli"
#ifndef RAY_TRACE_ANY
#include "raytracing/ray_hit_remap.hlsli"
#endif

struct RadeonTransform
{
    float4 row0;
    float4 row1;
    float4 row2;
};

cbuffer WideSceneTraceConstants : register(b0)
{
    uint gRayCount;
    uint gFirstWorldInstance;
    uint gNodeBits;
    uint gInstanceCount;
    uint gIndexedRays;
    uint gPrimitiveRemapCount;
}

StructuredBuffer<RadeonBvhNode> gTopNodes : register(t0);
StructuredBuffer<SharedBlasInstance> gInstances : register(t1);
StructuredBuffer<RadeonCompactWideNode> gWideNodes : register(t2);
StructuredBuffer<RadeonWideTriangle> gTriangles : register(t3);
RWStructuredBuffer<RadeonTransform> gTransforms : register(u0);
StructuredBuffer<uint> gActiveRayCount : register(t6);
RWStructuredBuffer<RayTracingRay> gRays : register(u2);
#ifdef RAY_TRACE_ANY
RWStructuredBuffer<uint> gHits : register(u3);
#else
StructuredBuffer<RayTracingInstanceHitRemap> gInstanceRemap : register(t4);
StructuredBuffer<uint> gPrimitiveRemap : register(t5);
RWStructuredBuffer<RayTracingHit> gHits : register(u3);
#endif
RWStructuredBuffer<uint> gStack : register(u4);
#ifdef RAY_TRACE_SAMPLE_TRAVERSAL
RWStructuredBuffer<uint4> gTraversalCounts : register(u5);
#endif

static const uint kGroupSize = kWideTraceGroupSize;
static const uint kLocalStackSize = kSharedWideLocalStackSize;
// The shared hierarchy uses 00 for TLAS, 10 for BLAS nodes and 11 for triangle clusters.
// The unused 01 tag identifies a compressed stack entry without changing the hierarchy format.
static const uint kPendingGroupTag = 0x40000000u;
static const uint kPendingParentMask = 0x00ffffffu;
static const uint gStackStride = min(gRayCount, kSharedWideStackSlots);
#include "raytracing/traversal/wide_stack.hlsli"

#if defined(RAY_TRACE_ANY) && !defined(RAY_TRACE_INDIRECT)
#include "raytracing/bvh/radeon_wide_compaction.hlsli"
#endif

uint packPendingGroup(uint parent, uint order)
{
    return kPendingGroupTag | (order << 24) | parent;
}

uint popPendingAddress(uint stack_index, uint local_index, uint instance, uint node_base, inout uint stack_size)
{
    const uint token = popPending(stack_index, local_index, stack_size);
    if ((token & kWideClusterTag) != kPendingGroupTag)
    {
        return token;
    }

    // BLAS siblings are popped before any earlier TLAS entry can switch instances.
    // The compressed token only needs the local parent index, even for high instance IDs.
    const uint parent = token & kPendingParentMask;
    const RadeonCompactWideNode node = gWideNodes[node_base + parent];
    const uint prefix = (instance << gNodeBits) | kWideLeafBit;
    const uint first = (token >> 24) & 3u;
    const uint second = (token >> 26) & 3u;
    const uint third = (token >> 28) & 3u;
    if (second != third)
    {
        if (stack_size + 2 > kStackCapacity)
        {
            // Leave the remaining siblings compressed when only one entry is free.
            pushPending(packPendingGroup(parent, second | (third << 2) | (third << 4)), stack_index, local_index, stack_size);
            return decodeCompactWideAddress(node, first) | prefix;
        }
        pushPending(decodeCompactWideAddress(node, third) | prefix, stack_index, local_index, stack_size);
    }
    pushPending(decodeCompactWideAddress(node, second) | prefix, stack_index, local_index, stack_size);
    return decodeCompactWideAddress(node, first) | prefix;
}

float2 intersectCompactWideBounds(uint3 packed_near, uint3 packed_far, uint slot, float3 step, float3 offset, float3 margin,
    bool3 parallel, float min_t, float max_t)
{
    const uint shift = slot * 8;
    const float3 q_near = float3((packed_near >> shift) & 255u);
    const float3 q_far = float3((packed_far >> shift) & 255u);
    const float3 near_distance = mad(q_near, step, offset) - margin;
    const float3 far_distance = mad(q_far, step, offset) + margin;
    return intersectSlabs(near_distance, far_distance, parallel, min_t, max_t);
}

void getLocalRay(RayTracingRay ray, uint instance, out float3 origin, out float3 direction)
{
    origin = ray.origin;
    direction = ray.direction;
#ifndef RAY_TRACE_WORLD_SPACE_ONLY
    if (instance < gFirstWorldInstance)
    {
        const RadeonTransform transform = gTransforms[2 * instance];
        origin = float3(dot(origin, transform.row0.xyz) + transform.row0.w,
            dot(origin, transform.row1.xyz) + transform.row1.w,
            dot(origin, transform.row2.xyz) + transform.row2.w);
        direction = float3(dot(direction, transform.row0.xyz), dot(direction, transform.row1.xyz), dot(direction, transform.row2.xyz));
    }
#endif
}

bool intersectPackedTriangle(uint index, float3 origin, float3 direction, float min_t, inout float max_t, inout float2 uv, inout uint primitive)
{
    const RadeonWideTriangle packed_triangle = gTriangles[index];
    if (intersectTriangle(asfloat(packed_triangle.v0_primitive.xyz), packed_triangle.v1, packed_triangle.v2, direction, origin, min_t, max_t, uv))
    {
        primitive = packed_triangle.v0_primitive.w;
        return true;
    }
    return false;
}

// Exceptional stack overflow path. The packed triangle ranges contain every original
// primitive, so even a pathological hierarchy can be traced without retaining a binary tree.
void traceAllTriangles(RayTracingRay ray, inout float max_t, inout float2 uv, inout uint primitive, inout uint hit_instance,
    inout uint triangle_tests)
{
    for (uint instance = 0; instance < gInstanceCount; ++instance)
    {
        const uint3 geometry = gInstances[instance].padding;
        float3 origin, direction;
        getLocalRay(ray, instance, origin, direction);
        for (uint i = 0; i < geometry.z; ++i)
        {
#ifdef RAY_TRACE_SAMPLE_TRAVERSAL
            ++triangle_tests;
#endif
            if (intersectPackedTriangle(geometry.y + i, origin, direction, ray.min_t, max_t, uv, primitive))
            {
                hit_instance = instance;
#ifdef RAY_TRACE_ANY
                return;
#endif
            }
        }
    }
}

void writeHit(uint ray_index, uint instance, uint primitive, float2 uv)
{
#ifdef RAY_TRACE_ANY
    gHits[ray_index] = instance;
#else
    RayTracingHit hit;
    hit.instance = instance;
    hit.primitive_index = primitive;
    hit.uv = uv;
    gHits[ray_index] = remapSceneHit(hit, gInstanceRemap, gPrimitiveRemap, gInstanceCount, gPrimitiveRemapCount);
#endif
}

#ifdef RAY_TRACE_SAMPLE_TRAVERSAL
void recordTraversal(uint ray_index, uint visits, uint triangles, uint entries)
{
    if ((ray_index & 63) != 0)
    {
        return;
    }
#ifdef RAY_TRACE_ANY
    const uint row = 1;
#else
    const uint row = 0;
#endif
    InterlockedAdd(gTraversalCounts[row].x, 1);
    InterlockedAdd(gTraversalCounts[row].y, visits);
    InterlockedAdd(gTraversalCounts[row].z, triangles);
    InterlockedAdd(gTraversalCounts[row].w, entries);
}
#endif

void traceRay(uint ray_index, uint count, uint stack_index, uint local_index)
{
    if (ray_index >= count)
    {
        return;
    }
#ifdef RAY_TRACE_INDIRECT
    // Sorted batches supply only a count and already have contiguous ray storage.
    [branch]
    if (gIndexedRays != 0)
    {
        ray_index = gActiveRayCount[kRayIndexHeaderWords + ray_index];
    }
#endif
    const RayTracingRay ray = gRays[ray_index];
    if (ray.max_t <= 0.0)
    {
        writeHit(ray_index, kWideInvalid, kWideInvalid, 0.0);
        return;
    }
    float max_t = ray.max_t;
    float2 uv = 0.0;
    uint primitive = kWideInvalid;
    uint hit_instance = kWideInvalid;
    const RadeonRaySlabs world_slabs = makeRaySlabs(ray.direction);
    float3 origin = ray.origin;
    float3 direction = ray.direction;
    RadeonRaySlabs slabs = world_slabs;
    uint instance = kWideInvalid;
    uint node_base = 0;
    uint triangle_base = 0;
    const uint node_mask = (1u << gNodeBits) - 1u;
    uint address = 0;
    uint stack_size = 0;
    bool overflow = false;
    uint triangle_tests = 0;
#ifdef RAY_TRACE_SAMPLE_TRAVERSAL
    uint visits = 0;
    uint entries = 0;
#endif
    while (address != kWideInvalid)
    {
#ifdef RAY_TRACE_SAMPLE_TRAVERSAL
        ++visits;
#endif
        if ((address & kWideLeafBit) == 0)
        {
            const RadeonBvhNode node = gTopNodes[address];
            const uint2 children = intersectChildren(node, world_slabs, ray.origin, ray.min_t, max_t);
            if (children.y != kWideInvalid)
            {
                if (stack_size == kStackCapacity)
                {
                    overflow = true;
                    break;
                }
                pushPending(children.y, stack_index, local_index, stack_size);
            }
            if (children.x != kWideInvalid)
            {
                address = children.x;
                continue;
            }
        }
        else
        {
            const uint next_instance = (address & ~kWideClusterTag) >> gNodeBits;
            if (next_instance != instance)
            {
                instance = next_instance;
                const uint3 geometry = gInstances[instance].padding;
                node_base = geometry.x;
                triangle_base = geometry.y;
#ifndef RAY_TRACE_WORLD_SPACE_ONLY
                getLocalRay(ray, instance, origin, direction);
                slabs = makeRaySlabs(direction);
#endif
#ifdef RAY_TRACE_SAMPLE_TRAVERSAL
                ++entries;
#endif
            }
            const uint local_address = address & node_mask;
            const uint base = local_address >> kWideCountBits;
            const uint child_count = (local_address & kWideCountMask) + 1;
            if (isWideCluster(address))
            {
                for (uint slot = 0; slot < child_count; ++slot)
                {
#ifdef RAY_TRACE_SAMPLE_TRAVERSAL
                    ++triangle_tests;
#endif
                    if (intersectPackedTriangle(triangle_base + base + slot, origin, direction, ray.min_t, max_t, uv, primitive))
                    {
                        hit_instance = instance;
#ifdef RAY_TRACE_ANY
#ifdef RAY_TRACE_SAMPLE_TRAVERSAL
                        recordTraversal(ray_index, visits, triangle_tests, entries);
#endif
                        writeHit(ray_index, hit_instance, primitive, uv);
                        return;
#endif
                    }
                }
            }
            else
            {
                const RadeonCompactWideNode node = gWideNodes[node_base + base];
                const float3 grid_origin = asfloat(node.origin_grid.xyz);
                const uint3 exponents = (node.origin_grid.w >> uint3(0, 8, 16)) & 255u;
                const float3 scale = asfloat(exponents << 23);
                const float3 step = scale * slabs.inverse_direction;
                const float3 offset = (grid_origin - origin) * slabs.inverse_direction;
                // Expand the interval to account for the rounding of the decoded world bounds and
                // ray-space arithmetic. This is constant for every child in the quantization grid.
                const float3 margin = ((abs(grid_origin) + scale * 255.0) * abs(slabs.inverse_direction) +
                    abs(offset) + abs(step) * 255.0) * 8e-7;
                const bool unbounded = isUnboundedWideNode(node) || !all(isfinite(margin));
                // Select the near and far coordinate words once for all four children.
                const uint3 packed_min = uint3(node.bases_min_xy.zw, node.min_z_max.x);
                const uint3 packed_max = node.min_z_max.yzw;
                const uint3 packed_near = select(step < 0.0, packed_max, packed_min);
                const uint3 packed_far = select(step < 0.0, packed_min, packed_max);
                const uint prefix = address & ~(node_mask | kWideClusterTag);
                uint nearest_slot = kWideInvalid;
                float nearest_t = max_t;
                uint pending_order = 0;
                uint pending_count = 0;
                [unroll]
                for (uint slot = 0; slot < 4; ++slot)
                {
                    if (slot < child_count)
                    {
                        const float2 interval = unbounded ? float2(ray.min_t, max_t) :
                            intersectCompactWideBounds(packed_near, packed_far, slot, step, offset, margin, slabs.parallel, ray.min_t, max_t);
                        if (interval.x <= interval.y)
                        {
                            uint pending_slot = slot;
                            if (nearest_slot == kWideInvalid || interval.x < nearest_t)
                            {
                                pending_slot = nearest_slot;
                                nearest_slot = slot;
                                nearest_t = interval.x;
                            }
                            if (pending_slot != kWideInvalid)
                            {
                                pending_order = (pending_order << 2) | pending_slot;
                                ++pending_count;
                            }
                        }
                    }
                }
                const bool group_pending = pending_count > 1 && base <= kPendingParentMask;
                const uint pending_words = group_pending ? 1 : pending_count;
                if (stack_size + pending_words > kStackCapacity)
                {
                    overflow = true;
                    break;
                }
                if (group_pending)
                {
                    if (pending_count == 2)
                    {
                        pending_order |= ((pending_order >> 2) & 3u) << 4;
                    }
                    pushPending(packPendingGroup(base, pending_order), stack_index, local_index, stack_size);
                }
                else
                {
                    // Preserve the original LIFO order even for oversized parent addresses.
                    for (uint i = pending_count; i > 0; --i)
                    {
                        const uint slot = (pending_order >> ((i - 1) * 2)) & 3u;
                        pushPending(decodeCompactWideAddress(node, slot) | prefix | kWideLeafBit, stack_index, local_index, stack_size);
                    }
                }
                if (nearest_slot != kWideInvalid)
                {
                    address = decodeCompactWideAddress(node, nearest_slot) | prefix | kWideLeafBit;
                    continue;
                }
            }
        }
        address = popPendingAddress(stack_index, local_index, instance, node_base, stack_size);
    }
    if (overflow)
    {
        traceAllTriangles(ray, max_t, uv, primitive, hit_instance, triangle_tests);
    }
#ifdef RAY_TRACE_SAMPLE_TRAVERSAL
    recordTraversal(ray_index, visits, triangle_tests, entries);
#endif
    writeHit(ray_index, hit_instance, primitive, uv);
}


[numthreads(kGroupSize, 1, 1)]
void computeShader(uint3 id : SV_DispatchThreadID, uint3 local_id : SV_GroupThreadID, uint3 group_id : SV_GroupID)
{
#ifdef RAY_TRACE_INDIRECT
    const uint count = min(gActiveRayCount[0], gRayCount);
#else
    const uint count = gRayCount;
#endif
    // Keep the loop group-uniform for local compaction, including the final partial group.
    // A lane always owns the same spill column, independent of the ray permutation.
    [loop]
    for (uint base = group_id.x * kGroupSize; base < count; base += kSharedWideStackSlots)
    {
        uint ray_index = base + local_id.x;
#if defined(RAY_TRACE_ANY) && !defined(RAY_TRACE_INDIRECT)
        // The next permutation reuses the LDS stacks of all waves in the group.
        if (base >= kSharedWideStackSlots)
        {
            GroupMemoryBarrierWithGroupSync();
        }
        ray_index = compactLocalRays(ray_index, count, local_id.x);
#endif
        traceRay(ray_index, count, id.x, local_id.x);
    }
}
