#ifndef RADEON_WIDE_BVH_HLSLI
#define RADEON_WIDE_BVH_HLSLI

// Both shared-wide builder and traversal must use the same value.
#ifndef WIDE_OCTANT_TRAVERSAL
#define WIDE_OCTANT_TRAVERSAL 0
#endif
static const bool kOctantAwareTraversal = WIDE_OCTANT_TRAVERSAL != 0;

static const uint kWideWidth = 4;

// Temporary full-precision child bounds used while constructing compressed nodes.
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

// Shared BVH4 uses three aligned 16-byte blocks. Children of each type occupy
// contiguous ranges, so two bases and packed metadata replace four addresses.
struct RadeonCompactWideNode
{
    uint4 origin_grid;
    uint4 bases_min_xy;
    uint4 min_z_max;
};

static const uint kCompactWideBaseMask = 0x07ffffff;
static const uint kCompactWideUnboundedBit = 0x08000000;
static const uint kCompactWideMaskShift = 28;

// The original primitive ID travels with the exact, unquantized vertices.
struct RadeonWideTriangle
{
    uint4 v0_primitive;
    float3 v1;
    float3 v2;
};

// One record per unique compressed BLAS, shared by all its instances.
struct RadeonSharedWideGeometry
{
    uint node_offset;
    uint triangle_offset;
    uint triangle_count;
    uint root_address;
    float3 bounds_min;
    uint padding0;
    float3 bounds_max;
    uint padding1;
};

static const uint kWideLeafBit = 0x80000000;
static const uint kWideClusterBit = 0x40000000;
static const uint kWideClusterTag = kWideLeafBit | kWideClusterBit;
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

uint encodeWideCluster(uint base, uint count)
{
    return kWideClusterTag | encodeWideNode(base, count);
}

bool isWideCluster(uint address)
{
    return address != kWideInvalid && (address & kWideClusterTag) == kWideClusterTag;
}

// The upper two bits distinguish TLAS nodes, wide internal nodes and triangle clusters.
uint encodeSharedWideReference(uint instance, uint address, uint node_bits)
{
    return (isWideCluster(address) ? kWideClusterTag : kWideLeafBit) |
        (instance << node_bits) | (address & ~kWideClusterTag);
}

bool isUnboundedWideNode(RadeonCompactWideNode node)
{
    // Failed grids have no scale exponents. Bit 27 of the first base remains
    // their marker, including hierarchies built before octant ordering.
    const bool marker = (node.bases_min_xy.x & kCompactWideUnboundedBit) != 0;
    return marker && (!kOctantAwareTraversal || (node.origin_grid.w & 0x00ffffffu) == 0);
}

uint compactWideOrderAxis(RadeonCompactWideNode node)
{
    // The unused bit below each child mask stores one axis-selector bit.
    return ((node.bases_min_xy.x >> 27) & 1u) | ((node.bases_min_xy.y >> 26) & 2u);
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

uint decodeCompactWideAddress(RadeonCompactWideNode node, uint slot)
{
    const uint inner_mask = node.bases_min_xy.x >> kCompactWideMaskShift;
    const uint double_leaf_mask = node.bases_min_xy.y >> kCompactWideMaskShift;
    const uint previous = (1u << slot) - 1;
    const uint previous_inner = previous & inner_mask;
    const uint previous_leaves = previous & ~inner_mask;
    const bool is_inner = (inner_mask & (1u << slot)) != 0;
    const uint child_count = ((node.origin_grid.w >> (24 + slot * 2)) & 3u) + 1;
    const uint node_base = (node.bases_min_xy.x & kCompactWideBaseMask) + countbits(previous_inner);
    // Each earlier leaf contributes one or two packed triangles.
    const uint triangle_base = (node.bases_min_xy.y & kCompactWideBaseMask) +
        countbits(previous_leaves) + countbits(previous_leaves & double_leaf_mask);
    return is_inner ? encodeWideNode(node_base, child_count) : encodeWideCluster(triangle_base, child_count);
}

RadeonWideChild decodeCompressedChild(RadeonCompactWideNode node, uint slot)
{
    const uint shift = slot * 8;
    const float3 origin = asfloat(node.origin_grid.xyz);
    const uint3 exponents = (node.origin_grid.w >> uint3(0, 8, 16)) & 255u;
    const float3 scale = asfloat(exponents << 23);
    const uint3 packed_min = uint3(node.bases_min_xy.zw, node.min_z_max.x);
    RadeonWideChild child;
    child.bounds_min = decodeCompressedBounds(origin, scale, (packed_min >> shift) & 255u);
    child.bounds_max = decodeCompressedBounds(origin, scale, (node.min_z_max.yzw >> shift) & 255u);
    child.address = decodeCompactWideAddress(node, slot);
    child.padding = 0;
    return child;
}

#endif
