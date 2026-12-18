#ifndef RADEON_WIDE_BVH_HLSLI
#define RADEON_WIDE_BVH_HLSLI

// A wide node is a contiguous range of child records with full-precision bounds.
// Leaf addresses reference the original triangle nodes in the binary hierarchy.
struct RadeonWideChild
{
    float3 bounds_min;
    uint address;
    float3 bounds_max;
    uint padding;
};

// Four aligned 16-byte blocks with the original compressed-node byte layout.
// Bit-casting the grid preserves compatibility with already built hierarchies.
struct RadeonCompressedWideNode
{
    uint4 origin_scale_x;
    uint4 scale_yz_addresses_xy;
    uint4 addresses_zw_min_xy;
    uint4 min_z_max;
};

static const uint kWideLeafBit = 0x80000000;
static const uint kWideInvalid = 0xffffffff;
static const uint kWideCountBits = 3;
static const uint kWideCountMask = 7;

uint encodeWideNode(uint base, uint count)
{
    return (base << kWideCountBits) | (count - 1);
}

uint encodeWideLeaf(uint binary_index)
{
    return kWideLeafBit | binary_index;
}

float3 decodeCompressedBounds(float3 origin, float3 scale, uint3 coordinates)
{
    // Use the same floating-point operations in the builder and traversal.
    precise float3 decoded = origin + scale * float3(coordinates);
    return decoded;
}

RadeonWideChild decodeCompressedChild(RadeonCompressedWideNode node, uint slot)
{
    const uint shift = slot * 8;
    const float3 origin = asfloat(node.origin_scale_x.xyz);
    const float3 scale = asfloat(uint3(node.origin_scale_x.w, node.scale_yz_addresses_xy.xy));
    const uint3 packed_min = uint3(node.addresses_zw_min_xy.zw, node.min_z_max.x);
    const uint4 addresses = uint4(node.scale_yz_addresses_xy.zw, node.addresses_zw_min_xy.xy);
    RadeonWideChild child;
    child.bounds_min = decodeCompressedBounds(origin, scale, (packed_min >> shift) & 255u);
    child.bounds_max = decodeCompressedBounds(origin, scale, (node.min_z_max.yzw >> shift) & 255u);
    child.address = addresses[slot];
    child.padding = 0;
    return child;
}

#endif
