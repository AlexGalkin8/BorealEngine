#include "gi/radeon_intersections.hlsli"
#include "gi/radeon_wide_bvh.hlsli"

cbuffer WideTraceConstants : register(b0)
{
    uint gRayCount;
    uint gTriangleCount;
}

StructuredBuffer<RadeonWideTriangle> gTriangles : register(t0);
StructuredBuffer<RadeonCompressedWideNode> gCompressedNodes : register(t1);
StructuredBuffer<uint> gAddresses : register(t2);
RWStructuredBuffer<uint> gActiveRayCount : register(u0);
RWStructuredBuffer<SoftwareGiRay> gRays : register(u1);
#ifdef RAY_TRACE_ANY
RWStructuredBuffer<uint> gHits : register(u2);
#else
RWStructuredBuffer<SoftwareGiHit> gHits : register(u2);
#endif
static const uint kGroupSize = 128;
static const uint kStackWords = 64;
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

#ifdef RAY_TRACE_ANY
#include "gi/radeon_wide_compaction.hlsli"
#endif

void pushPending(uint address, uint ray_index, uint local_index, inout uint stack_size)
{
    if (stack_size < kLocalStackSize)
    {
        gLocalStack[local_index * kLocalStackSize + stack_size] = address;
    }
    else
    {
        gStack[ray_index * kStackWords + stack_size] = address;
    }
    ++stack_size;
}

uint popPending(uint ray_index, uint local_index, inout uint stack_size)
{
    --stack_size;
    if (stack_size < kLocalStackSize)
    {
        return gLocalStack[local_index * kLocalStackSize + stack_size];
    }
    return gStack[ray_index * kStackWords + stack_size];
}

// A full pending stack must not drop intersections. Preserve the closest hit
// and scan packed leaves only on overflow, without retaining the build input.
void tracePackedFallback(float3 origin, float3 direction, float min_t, inout float max_t, inout float2 uv, inout uint primitive)
{
    [loop]
    for (uint i = 0; i < gTriangleCount; ++i)
    {
        const RadeonWideTriangle leaf = gTriangles[i];
        if (intersectTriangle(asfloat(leaf.v0_primitive.xyz), leaf.v1, leaf.v2, direction, origin, min_t, max_t, uv))
        {
            primitive = leaf.v0_primitive.w;
#ifdef RAY_TRACE_ANY
            return;
#endif
        }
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
#if defined(WIDE_CLOSEST_RAYS_PER_LANE)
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
    bool stack_overflow = false;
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
            stack_overflow = false;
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
    float max_t = ray.max_t;
    float2 uv = 0.0;
    uint primitive = kWideInvalid;
    uint stack_size = 0;
    uint address = max_t > 0.0 ? gAddresses[0] : kWideInvalid;
    bool stack_overflow = false;
    while (address != kWideInvalid)
#endif
    {
        // The bounded and continuous schedules share the same traversal body.
        if ((address & kWideLeafBit) != 0)
        {
#if defined(WIDE_CLOSEST_RAYS_PER_LANE)
            float2 uv = 0.0;
#endif
            const uint base = (address & ~kWideClusterTag) >> kWideCountBits;
            // A singleton leaf needs one fetch and no dynamic triangle loop.
            const uint count = WIDE_LEAF_CLUSTERS == 1 ? 1u : (address & kWideCountMask) + 1;
            for (uint slot = 0; slot < count; ++slot)
            {
                const RadeonWideTriangle packed_triangle = gTriangles[base + slot];
                if (intersectTriangle(asfloat(packed_triangle.v0_primitive.xyz), packed_triangle.v1, packed_triangle.v2,
                    ray.direction, ray.origin, ray.min_t, max_t, uv))
                {
#if defined(WIDE_CLOSEST_RAYS_PER_LANE)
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
        }
        else
        {
            const uint base = address >> kWideCountBits;
            const uint count = (address & kWideCountMask) + 1;
            const RadeonCompressedWideNode node = gCompressedNodes[base];
            uint nearest = kWideInvalid;
            float nearest_t = asfloat(0x7f800000);
            // Follow the nearest child immediately and defer the remaining intersections.
            [unroll]
            for (uint slot = 0; slot < kWideWidth; ++slot)
            {
                if (slot < count)
                {
                    const RadeonWideChild child = decodeCompressedChild(node, slot);
                    // Negative scale marks an unrepresentable grid. Visit every child conservatively.
                    const float2 interval = asfloat(node.origin_scale_x.w) < 0.0 ? float2(ray.min_t, max_t) :
                        intersectBounds(ray.origin, slabs, child.bounds_min, child.bounds_max, ray.min_t, max_t);
                    if (interval.x <= interval.y)
                    {
                        uint pending = child.address;
                        if (nearest == kWideInvalid || interval.x < nearest_t)
                        {
                            pending = nearest;
                            nearest = child.address;
                            nearest_t = interval.x;
                        }
                        if (pending != kWideInvalid)
                        {
                            if (stack_size == kStackCapacity)
                            {
                                stack_overflow = true;
                                break;
                            }
                            pushPending(pending, ray_index, local_id.x, stack_size);
                        }
                    }
                }
            }
            if (stack_overflow)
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
            address = popPending(ray_index, local_id.x, stack_size);
        }
    }
#if defined(WIDE_CLOSEST_RAYS_PER_LANE)
            if (stack_overflow || address == kWideInvalid)
            {
                const uint3 saved_hit = gLocalHits[local_id.x];
                float2 uv = asfloat(saved_hit.xy);
                uint primitive = saved_hit.z;
                if (stack_overflow)
                {
                    tracePackedFallback(ray.origin, ray.direction, ray.min_t, max_t, uv, primitive);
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
    if (stack_overflow)
    {
        tracePackedFallback(ray.origin, ray.direction, ray.min_t, max_t, uv, primitive);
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
