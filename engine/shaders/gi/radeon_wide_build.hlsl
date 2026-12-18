#include "gi/radeon_bvh_layout.hlsli"
#include "gi/radeon_wide_bvh.hlsli"

// Collapse two or three binary levels, preserving every original child bound and triangle.
static const uint kWideLevels = WIDE_WIDTH == 4 ? 2 : 3;

cbuffer WideBuildConstants : register(b0)
{
    uint gInternalCount;
    uint gFirstNode;
}

StructuredBuffer<RadeonBvhNode> gBinaryNodes : register(t0);
RWStructuredBuffer<uint> gAddresses : register(u0);
#ifdef WIDE_COMPRESSED
RWStructuredBuffer<RadeonCompressedWideNode> gCompressedNodes : register(u1);
#else
RWStructuredBuffer<RadeonWideChild> gChildren : register(u1);
#endif
RWStructuredBuffer<uint> gNextChild : register(u2);

RadeonWideChild makeChild(uint index, float3 bounds_min, float3 bounds_max)
{
    RadeonWideChild child;
    child.address = index;
    child.bounds_min = bounds_min;
    child.bounds_max = bounds_max;
    child.padding = 0;
    return child;
}

uint getFrontier(uint index, out RadeonWideChild children[WIDE_WIDTH])
{
    const RadeonBvhNode root = gBinaryNodes[index];
    children[0] = makeChild(root.left_child, root.left_min_or_v0, root.left_max_or_v1);
    children[1] = makeChild(root.right_child, root.right_min_or_v2, root.right_max_or_v3);
    uint count = 2;
    [unroll]
    for (uint level = 1; level < kWideLevels; ++level)
    {
        const uint previous_count = count;
        for (uint slot = 0; slot < previous_count; ++slot)
        {
            if (children[slot].address < gInternalCount)
            {
                const RadeonBvhNode node = gBinaryNodes[children[slot].address];
                children[slot] = makeChild(node.left_child, node.left_min_or_v0, node.left_max_or_v1);
                children[count++] = makeChild(node.right_child, node.right_min_or_v2, node.right_max_or_v3);
            }
        }
    }
    return count;
}

bool isWideRoot(uint index)
{
    uint depth = 0;
    // The third word of an original Radeon Rays 4.1 node is its parent index.
    while (index != 0)
    {
        index = gBinaryNodes[index].unused0;
        ++depth;
    }
    return depth % kWideLevels == 0;
}

#ifdef WIDE_COMPRESSED
RadeonCompressedWideNode compressNode(RadeonWideChild children[WIDE_WIDTH], uint count)
{
    RadeonCompressedWideNode result = (RadeonCompressedWideNode)0;
    float3 bounds_min = children[0].bounds_min;
    float3 bounds_max = children[0].bounds_max;
    for (uint slot = 1; slot < count; ++slot)
    {
        bounds_min = min(bounds_min, children[slot].bounds_min);
        bounds_max = max(bounds_max, children[slot].bounds_max);
    }
    // Reserve one quantization step at the upper end for floating-point rounding.
    const float3 origin = bounds_min;
    const float3 scale = (bounds_max - bounds_min) / 254.0;
    // The first child address is the unrepresentable-grid sentinel until encoding succeeds.
    result.scale_yz_addresses_xy.z = kWideInvalid;
    if (!all(isfinite(origin)) || !all(isfinite(scale)) || any(scale < 0.0))
    {
        return result;
    }
    const float3 safe_scale = max(scale, asfloat(0x00800000));
    uint3 packed_min = 0;
    uint3 packed_max = 0;
    uint4 addresses = kWideInvalid;
    for (uint slot = 0; slot < count; ++slot)
    {
        const RadeonWideChild child = children[slot];
        if (!all(isfinite(child.bounds_min)) || !all(isfinite(child.bounds_max)))
        {
            return result;
        }
        uint3 lower = uint3(floor(clamp((child.bounds_min - origin) / safe_scale, 0.0, 255.0)));
        uint3 upper = uint3(ceil(clamp((child.bounds_max - origin) / safe_scale, 0.0, 255.0)));

        // Correct a possible one-cell rounding error and verify the actual decoded bounds.
        const float3 decoded_min = decodeCompressedBounds(origin, scale, lower);
        const float3 decoded_max = decodeCompressedBounds(origin, scale, upper);
        lower = uint3(max(int3(lower) - int3(decoded_min > child.bounds_min), 0));
        upper = min(upper + uint3(decoded_max < child.bounds_max), 255u);
        const float3 final_min = decodeCompressedBounds(origin, scale, lower);
        const float3 final_max = decodeCompressedBounds(origin, scale, upper);
        if (!all(isfinite(final_min)) || !all(isfinite(final_max)) ||
            !all(final_min <= child.bounds_min) || !all(final_max >= child.bounds_max))
        {
            // Traversal restarts in the binary hierarchy for an unrepresentable grid.
            return result;
        }
        addresses[slot] = child.address;
        packed_min |= lower << (slot * 8);
        packed_max |= upper << (slot * 8);
    }
    result.origin_scale_x = uint4(asuint(origin), asuint(scale.x));
    result.scale_yz_addresses_xy = uint4(asuint(scale.yz), addresses.xy);
    result.addresses_zw_min_xy = uint4(addresses.zw, packed_min.xy);
    result.min_z_max = uint4(packed_min.z, packed_max);
    return result;
}
#endif

[numthreads(128, 1, 1)]
void computeShader(uint3 id : SV_DispatchThreadID)
{
    const uint index = gFirstNode + id.x;
#ifdef WIDE_EMIT
    if (index >= gInternalCount)
    {
        return;
    }
    if (gAddresses[index] == kWideInvalid)
    {
        return;
    }
    RadeonWideChild children[WIDE_WIDTH];
    const uint count = getFrontier(index, children);
    const uint base = gAddresses[index] >> kWideCountBits;
    for (uint slot = 0; slot < count; ++slot)
    {
        RadeonWideChild child = children[slot];
        if (child.address >= gInternalCount)
        {
            child.address = encodeWideLeaf(child.address);
        }
        else
        {
            child.address = gAddresses[child.address];
        }
#ifdef WIDE_COMPRESSED
        children[slot] = child;
#else
        gChildren[base + slot] = child;
#endif
    }
#ifdef WIDE_COMPRESSED
    gCompressedNodes[base] = compressNode(children, count);
#endif
#else
    if (gInternalCount == 0)
    {
        if (index == 0)
        {
            gAddresses[0] = encodeWideLeaf(0);
        }
        return;
    }
    uint count = 0;
    if (index < gInternalCount)
    {
        if (isWideRoot(index))
        {
            RadeonWideChild children[WIDE_WIDTH];
            count = getFrontier(index, children);
        }
    }
#ifdef WIDE_COMPRESSED
    const uint allocation_count = count == 0 ? 0 : 1;
#else
    const uint allocation_count = count;
#endif
    const uint wave_count = WaveActiveSum(allocation_count);
    uint wave_base = 0;
    if (WaveIsFirstLane() && wave_count != 0)
    {
        InterlockedAdd(gNextChild[0], wave_count, wave_base);
    }
    wave_base = WaveReadLaneFirst(wave_base);
    const uint offset = WavePrefixSum(allocation_count);
    if (index < gInternalCount)
    {
        gAddresses[index] = count == 0 ? kWideInvalid : encodeWideNode(wave_base + offset, count);
    }
#endif
}
