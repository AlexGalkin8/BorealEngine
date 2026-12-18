#include "gi/radeon_bvh_layout.hlsli"

cbuffer PackConstants : register(b0)
{
    uint gNodeCount;
    uint gDestinationBase;
    uint gFirstWorldInstance;
    uint gInstance;
    uint gFirstNode;
}

StructuredBuffer<RadeonBvhNode> gSourceNodes : register(t0);
StructuredBuffer<uint> gInstanceRoots : register(t1);
RWStructuredBuffer<RadeonBvhNode> gPackedNodes : register(u0);

#ifdef PACK_TOP_LEVEL
uint resolveChild(uint child)
{
    const RadeonBvhNode node = gSourceNodes[child];
    if (node.left_child == kRadeonLeaf && node.right_child >= gFirstWorldInstance)
    {
        return gInstanceRoots[node.right_child];
    }
    return child;
}
#endif

[numthreads(128, 1, 1)]
void computeShader(uint3 id : SV_DispatchThreadID)
{
    const uint index = gFirstNode + id.x;
    if (index >= gNodeCount)
    {
        return;
    }
    RadeonBvhNode node = gSourceNodes[index];
#ifdef PACK_TOP_LEVEL
    if (node.left_child != kRadeonLeaf)
    {
        node.left_child = resolveChild(node.left_child);
        node.right_child = resolveChild(node.right_child);
    }
#else
    if (node.left_child != kRadeonLeaf)
    {
        node.left_child += gDestinationBase;
        node.right_child += gDestinationBase;
    }
    else
    {
        // Static leaves can be reached directly from the TLAS, so carry their instance identity.
        node.unused0 = gInstance;
    }
#endif
    gPackedNodes[gDestinationBase + index] = node;
}
