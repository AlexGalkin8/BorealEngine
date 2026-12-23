#ifndef BOREAL_WIDE_COMPRESSION_HLSLI
#define BOREAL_WIDE_COMPRESSION_HLSLI

#ifdef WIDE_SHARED_BUILD
uint3 compactWideGridExponents(float3 extent)
{
    const uint3 bits = asuint(extent / 254.0);
    uint3 exponents = (bits >> 23) & 255u;
    exponents += uint3((bits & 0x007fffffu) != 0);
    return max(exponents, uint3(extent > 0.0));
}
#endif

bool quantizeWideBounds(RadeonWideChild children[kWideWidth], uint count, out float3 origin, out float3 scale,
    out uint3 packed_min, out uint3 packed_max)
{
    float3 bounds_min = children[0].bounds_min;
    float3 bounds_max = children[0].bounds_max;
    for (uint slot = 1; slot < count; ++slot)
    {
        bounds_min = min(bounds_min, children[slot].bounds_min);
        bounds_max = max(bounds_max, children[slot].bounds_max);
    }

    // Reserve one quantization step at the upper end for floating-point rounding.
    origin = bounds_min;
    const float3 extent = bounds_max - bounds_min;
    scale = extent / 254.0;
    packed_min = 0;
    packed_max = 0;
    if (!all(isfinite(origin)) || !all(isfinite(scale)) || any(scale < 0.0))
    {
        return false;
    }
#ifdef WIDE_SHARED_BUILD
    // Round the required scale up to a power of two. Three IEEE exponent bytes
    // replace three 32-bit floats; zero extent uses a zero scale.
    const uint3 exponents = compactWideGridExponents(extent);
    scale = asfloat(exponents << 23);
    if (!all(isfinite(scale)))
    {
        return false;
    }
#endif
    const float3 safe_scale = max(scale, asfloat(0x00800000));
    for (uint slot = 0; slot < count; ++slot)
    {
        const RadeonWideChild child = children[slot];
        if (!all(isfinite(child.bounds_min)) || !all(isfinite(child.bounds_max)))
        {
            return false;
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
            return false;
        }
        packed_min |= lower << (slot * 8);
        packed_max |= upper << (slot * 8);
    }
    return true;
}

#ifdef WIDE_SHARED_BUILD
RadeonCompactWideNode compressNode(RadeonWideChild children[kWideWidth], uint count)
{
    RadeonCompactWideNode result = (RadeonCompactWideNode)0;
    uint node_base = 0;
    uint triangle_base = 0;
    uint inner_mask = 0;
    uint leaf_mask = 0;
    uint double_leaf_mask = 0;
    uint packed_counts = 0;
    for (uint slot = 0; slot < count; ++slot)
    {
        const uint address = children[slot].address;
        const uint bit = 1u << slot;
        const uint count_minus_one = address & kWideCountMask;
        packed_counts |= count_minus_one << (slot * 2);
        if (isWideCluster(address))
        {
            if (leaf_mask == 0)
            {
                triangle_base = (address & ~kWideClusterTag) >> kWideCountBits;
            }
            leaf_mask |= bit;
            if (count_minus_one != 0)
            {
                double_leaf_mask |= bit;
            }
        }
        else
        {
            if (inner_mask == 0)
            {
                node_base = address >> kWideCountBits;
            }
            inner_mask |= bit;
        }
    }

    // The shared reference bit budget guarantees 27-bit BLAS-local indices.
    result.bases_min_xy.xy = uint2(node_base | (inner_mask << kCompactWideMaskShift),
        triangle_base | (double_leaf_mask << kCompactWideMaskShift));
    result.origin_grid.w = packed_counts << 24;

    float3 origin, scale;
    uint3 packed_min, packed_max;
    if (!quantizeWideBounds(children, count, origin, scale, packed_min, packed_max))
    {
        // Retain valid child references and skip rejection at this node.
        result.bases_min_xy.x |= kCompactWideUnboundedBit;
        return result;
    }
    const uint3 exponents = asuint(scale) >> 23;
    result.origin_grid.xyz = asuint(origin);
    result.origin_grid.w |= exponents.x | (exponents.y << 8) | (exponents.z << 16);
    result.bases_min_xy.zw = packed_min.xy;
    result.min_z_max = uint4(packed_min.z, packed_max);
    return result;
}
#else
RadeonCompressedWideNode compressNode(RadeonWideChild children[kWideWidth], uint count)
{
    RadeonCompressedWideNode result = (RadeonCompressedWideNode)0;
    float3 origin, scale;
    uint3 packed_min, packed_max;
    if (!quantizeWideBounds(children, count, origin, scale, packed_min, packed_max))
    {
        // Keep child addresses intact. A negative scale tells traversal to skip this node's bounds test.
        origin = 0.0;
        scale = -1.0;
        packed_min = 0;
        packed_max = 0;
    }
    uint4 addresses = kWideInvalid;
    for (uint slot = 0; slot < count; ++slot)
    {
        addresses[slot] = children[slot].address;
    }
    result.origin_scale_x = uint4(asuint(origin), asuint(scale.x));
    result.scale_yz_addresses_xy = uint4(asuint(scale.yz), addresses.xy);
    result.addresses_zw_min_xy = uint4(addresses.zw, packed_min.xy);
    result.min_z_max = uint4(packed_min.z, packed_max);
    return result;
}
#endif

#endif // BOREAL_WIDE_COMPRESSION_HLSLI
