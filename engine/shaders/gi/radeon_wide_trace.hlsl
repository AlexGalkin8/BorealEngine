#include "gi/radeon_intersections.hlsli"
#include "gi/radeon_wide_bvh.hlsli"

cbuffer WideTraceConstants : register(b0)
{
    uint gRayCount;
}

StructuredBuffer<RadeonBvhNode> gBinaryNodes : register(t0);
#ifdef WIDE_COMPRESSED
StructuredBuffer<RadeonCompressedWideNode> gCompressedNodes : register(t1);
#else
StructuredBuffer<RadeonWideChild> gChildren : register(t1);
#endif
StructuredBuffer<uint> gAddresses : register(t2);
RWStructuredBuffer<uint> gActiveRayCount : register(u0);
RWStructuredBuffer<SoftwareGiRay> gRays : register(u1);
#ifdef RAY_TRACE_ANY
RWStructuredBuffer<uint> gHits : register(u2);
#else
RWStructuredBuffer<SoftwareGiHit> gHits : register(u2);
#endif
static const uint kGroupSize = 64;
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
static const uint kLocalStackSize = 16;
static const uint kStackCapacity = kStackWords;
groupshared uint gLocalStack[kGroupSize * kLocalStackSize];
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
void traceBinaryStackless(float3 origin, float3 direction, float3 inverse_direction, float min_t,
    inout float max_t, inout float2 uv, inout uint primitive)
{
    uint index = 0;
    uint previous = kWideInvalid;
    while (index != kWideInvalid)
    {
        const RadeonBvhNode node = gBinaryNodes[index];
        const uint parent = index == 0 ? kWideInvalid : node.unused0;
        uint next = parent;
        if (previous == parent && node.left_child == kRadeonLeaf)
        {
            if (intersectTriangle(node, direction, origin, min_t, max_t, uv))
            {
                primitive = node.right_child;
#ifdef RAY_TRACE_ANY
                return;
#endif
            }
        }
        else if (node.left_child != kRadeonLeaf)
        {
            if (previous == parent)
            {
                const float2 left = intersectBounds(origin, inverse_direction, node.left_min_or_v0, node.left_max_or_v1, min_t, max_t);
                if (left.x <= left.y)
                {
                    next = node.left_child;
                }
            }
            if (next == parent && (previous == parent || previous == node.left_child))
            {
                const float2 right = intersectBounds(origin, inverse_direction, node.right_min_or_v2, node.right_max_or_v3, min_t, max_t);
                if (right.x <= right.y)
                {
                    next = node.right_child;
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
    const SoftwareGiRay ray = gRays[ray_index];
    const float3 inverse_direction = inverseRayDirection(ray.direction);
#ifdef WIDE_PRUNE_PENDING
    const float3 origin_product = abs(ray.origin * inverse_direction);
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
    {
        if ((address & kWideLeafBit) != 0)
        {
            const RadeonBvhNode node = gBinaryNodes[address & ~kWideLeafBit];
            if (intersectTriangle(node, ray.direction, ray.origin, ray.min_t, max_t, uv))
            {
                primitive = node.right_child;
#ifdef RAY_TRACE_ANY
                break;
#endif
            }
        }
        else
        {
            const uint base = address >> kWideCountBits;
            const uint count = (address & kWideCountMask) + 1;
#ifdef WIDE_COMPRESSED
            const RadeonCompressedWideNode node = gCompressedNodes[base];
            if (node.scale_yz_addresses_xy.z == kWideInvalid)
            {
                fallback_to_binary = true;
                break;
            }
#endif
            uint nearest = kWideInvalid;
            float nearest_t = asfloat(0x7f800000);
            // Follow the nearest child immediately and defer the remaining intersections.
            [unroll]
            for (uint slot = 0; slot < WIDE_WIDTH; ++slot)
            {
                if (slot < count)
                {
#ifdef WIDE_COMPRESSED
                    const RadeonWideChild child = decodeCompressedChild(node, slot);
#else
                    const RadeonWideChild child = gChildren[base + slot];
#endif
                    const float2 interval = intersectBounds(ray.origin, inverse_direction, child.bounds_min, child.bounds_max, ray.min_t, max_t);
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
    if (fallback_to_binary)
    {
        traceBinaryStackless(ray.origin, ray.direction, inverse_direction, ray.min_t, max_t, uv, primitive);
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
}
