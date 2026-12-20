#include "gi/radeon_intersections.hlsli"
#include "gi/radeon_wide_bvh.hlsli"

cbuffer WideTraceConstants : register(b0)
{
    uint gRayCount;
}

StructuredBuffer<RadeonBvhNode> gBinaryNodes : register(t0);
StructuredBuffer<RadeonCompressedWideNode> gCompressedNodes : register(t1);
StructuredBuffer<uint> gAddresses : register(t2);
#ifdef WIDE_LEAF_CLUSTERS
StructuredBuffer<RadeonWideTriangle> gTriangles : register(t3);
#endif
RWStructuredBuffer<uint> gActiveRayCount : register(u0);
RWStructuredBuffer<SoftwareGiRay> gRays : register(u1);
#ifdef RAY_TRACE_ANY
RWStructuredBuffer<uint> gHits : register(u2);
#else
RWStructuredBuffer<SoftwareGiHit> gHits : register(u2);
#endif
static const uint kGroupSize = 128;
static const uint kStackWords = 64;
#ifdef WIDE_PRUNE_PENDING
// A closest-hit entry stores the node address and the original entry distance.
// Use the existing 64-word global scratch allocation for 32 spilled pairs.
// The binary fallback handles unusually deep pending stacks.
RWStructuredBuffer<uint2> gStack : register(u3);
static const uint kLocalStackSize = 8;
static const uint kGlobalStackSize = kStackWords / 2;
static const uint kStackCapacity = kLocalStackSize + kGlobalStackSize;
groupshared uint2 gLocalStack[kGroupSize * kLocalStackSize];
#else
RWStructuredBuffer<uint> gStack : register(u3);
#if defined(WIDE_CLOSEST_RAYS_PER_LANE)
// Keep barycentrics and primitive ID in LDS within the original 12-word budget per lane.
static const uint kLocalStackSize = 9;
groupshared uint3 gLocalHits[kGroupSize];
#else
static const uint kLocalStackSize = 12;
#endif
static const uint kStackCapacity = kStackWords;
groupshared uint gLocalStack[kGroupSize * kLocalStackSize];
#endif

#ifdef RAY_TRACE_ANY
#include "gi/radeon_wide_compaction.hlsli"
#endif

void pushPending(uint address, float entry, uint ray_index, uint local_index, inout uint stack_size)
{
#ifdef WIDE_PRUNE_PENDING
    const uint2 pending = uint2(address, asuint(entry));
    if (stack_size < kLocalStackSize)
    {
        gLocalStack[stack_size * kGroupSize + local_index] = pending;
    }
    else
    {
        gStack[ray_index * kGlobalStackSize + stack_size - kLocalStackSize] = pending;
    }
#else
    if (stack_size < kLocalStackSize)
    {
        gLocalStack[local_index * kLocalStackSize + stack_size] = address;
    }
    else
    {
        gStack[ray_index * kStackWords + stack_size] = address;
    }
#endif
    ++stack_size;
}

uint popPending(uint ray_index, uint local_index, float closest_t, float entry_bias, inout uint stack_size)
{
#ifdef WIDE_PRUNE_PENDING
    while (stack_size != 0)
    {
        --stack_size;
        uint2 pending;
        if (stack_size < kLocalStackSize)
        {
            pending = gLocalStack[stack_size * kGroupSize + local_index];
        }
        else
        {
            pending = gStack[ray_index * kGlobalStackSize + stack_size - kLocalStackSize];
        }
        const float entry = asfloat(pending.y);
        // Account for floating-point error in the slab products, reciprocal and
        // subtraction. The origin-dependent term is important far from the origin.
        const float conservative_entry = entry - (entry_bias + abs(entry) * 2e-6);
        if (!(conservative_entry > closest_t))
        {
            return pending.x;
        }
    }
    return kWideInvalid;
#else
    --stack_size;
    if (stack_size < kLocalStackSize)
    {
        return gLocalStack[local_index * kLocalStackSize + stack_size];
    }
    return gStack[ray_index * kStackWords + stack_size];
#endif
}

// Recover from a full wide stack or a compressed grid that cannot represent its
// bounds conservatively. Retain the closest hit while traversing the binary tree.
void traceBinaryStackless(float3 origin, float3 direction, RadeonRaySlabs slabs, float min_t,
    inout float max_t, inout float2 uv, inout uint primitive)
{
    uint index = 0;
    uint previous = kWideInvalid;
    while (index != kWideInvalid)
    {
        const uint left_child = gBinaryNodes[index].left_child;
        const uint parent = index == 0 ? kWideInvalid : gBinaryNodes[index].unused0;
        uint next = parent;
        if (previous == parent && left_child == kRadeonLeaf)
        {
            if (intersectTriangle(gBinaryNodes[index].left_min_or_v0, gBinaryNodes[index].left_max_or_v1,
                gBinaryNodes[index].right_min_or_v2, direction, origin, min_t, max_t, uv))
            {
                primitive = gBinaryNodes[index].right_child;
#ifdef RAY_TRACE_ANY
                return;
#endif
            }
        }
        else if (left_child != kRadeonLeaf)
        {
            if (previous == parent)
            {
                const float2 left = intersectBounds(origin, slabs, gBinaryNodes[index].left_min_or_v0,
                    gBinaryNodes[index].left_max_or_v1, min_t, max_t);
                if (left.x <= left.y)
                {
                    next = left_child;
                }
            }
            if (next == parent && (previous == parent || previous == left_child))
            {
                const float2 right = intersectBounds(origin, slabs, gBinaryNodes[index].right_min_or_v2,
                    gBinaryNodes[index].right_max_or_v3, min_t, max_t);
                if (right.x <= right.y)
                {
                    next = gBinaryNodes[index].right_child;
                }
            }
        }
        previous = index;
        index = next;
    }
}

[numthreads(kGroupSize, 1, 1)]
void computeShader(uint3 id : SV_DispatchThreadID, uint3 local_id : SV_GroupThreadID)
{
    uint ray_index = id.x;
#ifdef RAY_TRACE_INDIRECT
    const uint ray_count = gActiveRayCount[0];
#else
    const uint ray_count = gRayCount;
#endif
#ifdef RAY_TRACE_ANY
    ray_index = compactLocalRays(ray_index, ray_count, local_id.x);
#endif
#if defined(WIDE_CLOSEST_RAYS_PER_LANE) && !defined(WIDE_PRUNE_PENDING)
    // Each wave owns a contiguous block of rays. Idle lanes claim new rays from
    // that block, keeping hit and overflow-stack indices tied to the original ray.
    const uint rays_per_wave = WaveActiveCountBits(true) * WIDE_CLOSEST_RAYS_PER_LANE;
    if (local_id.x == 0)
    {
        gLocalStack[0] = 0;
    }
    GroupMemoryBarrierWithGroupSync();

    uint wave_offset = 0;
    if (WaveIsFirstLane())
    {
        InterlockedAdd(gLocalStack[0], rays_per_wave, wave_offset);
    }
    wave_offset = WaveReadLaneFirst(wave_offset);
    // All waves must reserve their ranges before the shared stack is reused.
    GroupMemoryBarrierWithGroupSync();

    const uint wave_begin = (id.x / kGroupSize) * (kGroupSize * WIDE_CLOSEST_RAYS_PER_LANE) + wave_offset;
    const uint wave_end = min(ray_count, wave_begin + rays_per_wave);
    if (wave_begin >= wave_end)
    {
        return;
    }

    uint next_ray = wave_begin;
    SoftwareGiRay ray = (SoftwareGiRay)0;
    RadeonRaySlabs slabs = (RadeonRaySlabs)0;
    float max_t = 0.0;
    uint stack_size = 0;
    uint address = kWideInvalid;
    bool assigned = false;
    bool fallback_to_binary = false;
    const float entry_bias = 0.0;
    const uint root_address = gAddresses[0];
    static const uint kTraversalSteps = 16;
    while (next_ray < wave_end || WaveActiveAnyTrue(assigned))
    {
        const bool needs_ray = !assigned;
        const uint available_lanes = WaveActiveCountBits(needs_ray);
        const uint candidate = next_ray + WavePrefixCountBits(needs_ray);
        if (needs_ray && candidate < wave_end)
        {
            ray_index = candidate;
            ray = gRays[ray_index];
            slabs = makeRaySlabs(ray.direction);
            max_t = ray.max_t;
            gLocalHits[local_id.x] = uint3(0, 0, kWideInvalid);
            stack_size = 0;
            address = max_t > 0.0 ? root_address : kWideInvalid;
            fallback_to_binary = false;
            assigned = true;
        }
        next_ray = min(next_ray + available_lanes, wave_end);

        if (assigned)
        {
            [loop]
            for (uint step = 0; step < kTraversalSteps && address != kWideInvalid; ++step)
#else
    if (ray_index >= ray_count)
    {
        return;
    }
    const SoftwareGiRay ray = gRays[ray_index];
    const RadeonRaySlabs slabs = makeRaySlabs(ray.direction);
#ifdef WIDE_PRUNE_PENDING
    const float3 origin_product = select(slabs.parallel, 0.0, abs(ray.origin * slabs.inverse_direction));
    const float entry_bias = max(max(origin_product.x, origin_product.y), origin_product.z) * 2e-6 + 1e-6;
#else
    const float entry_bias = 0.0;
#endif
    float max_t = ray.max_t;
    float2 uv = 0.0;
    uint primitive = kWideInvalid;
    uint stack_size = 0;
    uint address = max_t > 0.0 ? gAddresses[0] : kWideInvalid;
    bool fallback_to_binary = false;
    while (address != kWideInvalid)
#endif
    {
        // The bounded and continuous schedules share the same traversal body.
        if ((address & kWideLeafBit) != 0)
        {
#if defined(WIDE_CLOSEST_RAYS_PER_LANE) && !defined(WIDE_PRUNE_PENDING)
            float2 uv = 0.0;
#endif
#ifdef WIDE_LEAF_CLUSTERS
            const uint base = (address & ~kWideClusterTag) >> kWideCountBits;
            const uint count = (address & kWideCountMask) + 1;
            // Consecutive triangle records replace visits to individual binary leaf nodes.
            for (uint slot = 0; slot < count; ++slot)
            {
                const RadeonWideTriangle packed_triangle = gTriangles[base + slot];
                if (intersectTriangle(asfloat(packed_triangle.v0_primitive.xyz), packed_triangle.v1, packed_triangle.v2,
                    ray.direction, ray.origin, ray.min_t, max_t, uv))
                {
#if defined(WIDE_CLOSEST_RAYS_PER_LANE) && !defined(WIDE_PRUNE_PENDING)
                    gLocalHits[local_id.x] = uint3(asuint(uv), packed_triangle.v0_primitive.w);
#else
                    primitive = packed_triangle.v0_primitive.w;
#endif
#ifdef RAY_TRACE_ANY
                    break;
#endif
                }
            }
#ifdef RAY_TRACE_ANY
            if (primitive != kWideInvalid)
            {
                break;
            }
#endif
#else
            const RadeonBvhNode node = gBinaryNodes[address & ~kWideLeafBit];
            if (intersectTriangle(node, ray.direction, ray.origin, ray.min_t, max_t, uv))
            {
#if defined(WIDE_CLOSEST_RAYS_PER_LANE) && !defined(WIDE_PRUNE_PENDING)
                gLocalHits[local_id.x] = uint3(asuint(uv), node.right_child);
#else
                primitive = node.right_child;
#endif
#ifdef RAY_TRACE_ANY
                break;
#endif
            }
#endif
        }
        else
        {
            const uint base = address >> kWideCountBits;
            const uint count = (address & kWideCountMask) + 1;
            const RadeonCompressedWideNode node = gCompressedNodes[base];
            if (node.scale_yz_addresses_xy.z == kWideInvalid)
            {
                fallback_to_binary = true;
                break;
            }
            uint nearest = kWideInvalid;
            float nearest_t = asfloat(0x7f800000);
            // Follow the nearest child immediately and defer the remaining intersections.
            [unroll]
            for (uint slot = 0; slot < kWideWidth; ++slot)
            {
                if (slot < count)
                {
                    const RadeonWideChild child = decodeCompressedChild(node, slot);
                    const float2 interval = intersectBounds(ray.origin, slabs, child.bounds_min, child.bounds_max, ray.min_t, max_t);
                    if (interval.x <= interval.y)
                    {
                        uint pending = child.address;
                        float pending_t = interval.x;
                        if (nearest == kWideInvalid || interval.x < nearest_t)
                        {
                            pending = nearest;
                            pending_t = nearest_t;
                            nearest = child.address;
                            nearest_t = interval.x;
                        }
                        if (pending != kWideInvalid)
                        {
                            if (stack_size == kStackCapacity)
                            {
                                fallback_to_binary = true;
                                break;
                            }
                            pushPending(pending, pending_t, ray_index, local_id.x, stack_size);
                        }
                    }
                }
            }
            if (fallback_to_binary)
            {
                break;
            }
            if (nearest != kWideInvalid)
            {
                address = nearest;
                continue;
            }
        }
        address = kWideInvalid;
        if (stack_size != 0)
        {
            address = popPending(ray_index, local_id.x, max_t, entry_bias, stack_size);
        }
    }
#if defined(WIDE_CLOSEST_RAYS_PER_LANE) && !defined(WIDE_PRUNE_PENDING)
            if (fallback_to_binary || address == kWideInvalid)
            {
                const uint3 saved_hit = gLocalHits[local_id.x];
                float2 uv = asfloat(saved_hit.xy);
                uint primitive = saved_hit.z;
                if (fallback_to_binary)
                {
                    traceBinaryStackless(ray.origin, ray.direction, slabs, ray.min_t, max_t, uv, primitive);
                    address = kWideInvalid;
                }
                SoftwareGiHit hit;
                hit.uv = uv;
                hit.instance = primitive == kWideInvalid ? kWideInvalid : 0;
                hit.primitive_index = primitive;
                gHits[ray_index] = hit;
                assigned = false;
            }
        }
    }
#else
    if (fallback_to_binary)
    {
        traceBinaryStackless(ray.origin, ray.direction, slabs, ray.min_t, max_t, uv, primitive);
    }
#ifdef RAY_TRACE_ANY
    gHits[ray_index] = primitive;
#else
    SoftwareGiHit hit;
    hit.uv = uv;
    hit.instance = primitive == kWideInvalid ? kWideInvalid : 0;
    hit.primitive_index = primitive;
    gHits[ray_index] = hit;
#endif
#endif
}
