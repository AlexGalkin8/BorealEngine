#ifndef RADEON_BVH_LAYOUT_HLSLI
#define RADEON_BVH_LAYOUT_HLSLI

// Radeon Rays 4.1 DX12 BVH2 node layout (64 bytes).
struct RadeonBvhNode
{
    uint left_child;
    uint right_child;
    uint unused0;
    uint unused1;
    float3 left_min_or_v0;
    float3 left_max_or_v1;
    float3 right_min_or_v2;
    float3 right_max_or_v3;
};

struct SharedBlasInstance
{
    uint node_offset;
    uint3 padding;
    float4 row0;
    float4 row1;
    float4 row2;
};

static const uint kRadeonLeaf = 0xffffffff;
// A tagged reference carries the instance and BLAS-local node index in one stack word.
static const uint kSharedBlasReference = 0x80000000;

uint encodeSharedBlasReference(uint instance, uint node, uint node_bits)
{
    return kSharedBlasReference | (instance << node_bits) | node;
}

#endif
