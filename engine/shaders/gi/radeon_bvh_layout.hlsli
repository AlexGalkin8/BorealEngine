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

static const uint kRadeonLeaf = 0xffffffff;

#endif
