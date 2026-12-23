#include "raytracing/bvh/radeon_bvh_layout.hlsli"

cbuffer TreeletConstants : register(b0)
{
    uint gInternalCount;
    uint gFirstNode;
}

globallycoherent RWStructuredBuffer<RadeonBvhNode> gNodes : register(u0);
globallycoherent RWStructuredBuffer<uint> gArrivals : register(u1);
RWStructuredBuffer<uint> gCounters : register(u2);

static const uint kTreeletWidth = 4;
static const uint kArrivalMask = 3;
static const uint kLeafCountShift = 2;

struct TreeletChild
{
    float3 bounds_min;
    float3 bounds_max;
    uint index;
};

TreeletChild makeTreeletChild(uint index, float3 bounds_min, float3 bounds_max)
{
    TreeletChild child;
    child.index = index;
    child.bounds_min = bounds_min;
    child.bounds_max = bounds_max;
    return child;
}

float treeletArea(float3 bounds_min, float3 bounds_max, float inverse_extent)
{
    const float3 extent = max(bounds_max * 0.5 - bounds_min * 0.5, 0.0) * inverse_extent;
    return extent.x * extent.y + extent.x * extent.z + extent.y * extent.z;
}

float maskArea(TreeletChild children[kTreeletWidth], uint mask, float inverse_extent)
{
    const uint first = firstbitlow(mask);
    float3 bounds_min = children[first].bounds_min;
    float3 bounds_max = children[first].bounds_max;
    mask &= mask - 1;
    while (mask != 0)
    {
        const uint slot = firstbitlow(mask);
        bounds_min = min(bounds_min, children[slot].bounds_min);
        bounds_max = max(bounds_max, children[slot].bounds_max);
        mask &= mask - 1;
    }
    return treeletArea(bounds_min, bounds_max, inverse_extent);
}

// A treelet branch has at most three frontier roots. Their existing subtree
// costs are shared by every topology, so only the new internal AABBs matter.
float branchCost(TreeletChild children[kTreeletWidth], uint mask, float inverse_extent, out uint pair_mask)
{
    pair_mask = 0;
    const uint count = countbits(mask);
    if (count == 1)
    {
        return 0.0;
    }
    const float area = maskArea(children, mask, inverse_extent);
    if (count == 2)
    {
        return area;
    }

    float best_pair_area = 3.402823466e+38;
    uint remaining = mask;
    while (remaining != 0)
    {
        const uint single = 1u << firstbitlow(remaining);
        const uint pair = mask ^ single;
        const float pair_area = maskArea(children, pair, inverse_extent);
        if (pair_area < best_pair_area)
        {
            best_pair_area = pair_area;
            pair_mask = pair;
        }
        remaining &= remaining - 1;
    }
    return area + best_pair_area;
}

TreeletChild writeTreeletNode(uint index, TreeletChild left, TreeletChild right)
{
    RadeonBvhNode node = gNodes[index];
    node.left_child = left.index;
    node.right_child = right.index;
    node.left_min_or_v0 = left.bounds_min;
    node.left_max_or_v1 = left.bounds_max;
    node.right_min_or_v2 = right.bounds_min;
    node.right_max_or_v3 = right.bounds_max;
    gNodes[index] = node;
    // Update just the parent field; original leaf vertices and IDs are preserved.
    gNodes[left.index].unused0 = index;
    gNodes[right.index].unused0 = index;
    return makeTreeletChild(index, min(left.bounds_min, right.bounds_min), max(left.bounds_max, right.bounds_max));
}

TreeletChild emitBranch(TreeletChild children[kTreeletWidth], uint mask, uint pair_mask,
    uint spare[kTreeletWidth - 2], inout uint next_spare)
{
    const uint count = countbits(mask);
    if (count == 1)
    {
        return children[firstbitlow(mask)];
    }
    const uint pair = count == 2 ? mask : pair_mask;
    TreeletChild branch = writeTreeletNode(spare[next_spare++],
        children[firstbitlow(pair)], children[firstbithigh(pair)]);
    if (count == 3)
    {
        branch = writeTreeletNode(spare[next_spare++], branch, children[firstbitlow(mask ^ pair)]);
    }
    return branch;
}

bool optimizeTreelet(uint index)
{
    const RadeonBvhNode root = gNodes[index];
    const float3 bounds_min = min(root.left_min_or_v0, root.right_min_or_v2);
    const float3 bounds_max = max(root.left_max_or_v1, root.right_max_or_v3);
    const float3 extent = bounds_max * 0.5 - bounds_min * 0.5;
    if (!all(isfinite(extent)) || any(extent < 0.0))
    {
        return false;
    }
    const float inverse_extent = rcp(max(max(max(extent.x, extent.y), extent.z), 1e-18));
    TreeletChild children[kTreeletWidth];
    uint spare[kTreeletWidth - 2];
    children[0] = makeTreeletChild(root.left_child, root.left_min_or_v0, root.left_max_or_v1);
    children[1] = makeTreeletChild(root.right_child, root.right_min_or_v2, root.right_max_or_v3);
    uint count = 2;
    float original_cost = 0.0;

    // Expand the largest internal bound until the treelet has four frontier
    // subtrees. The removed internal records are recycled during reconstruction.
    while (count < kTreeletWidth)
    {
        uint selected = kRadeonLeaf;
        float largest = -1.0;
        for (uint slot = 0; slot < count; ++slot)
        {
            if (children[slot].index < gInternalCount)
            {
                const float area = treeletArea(children[slot].bounds_min, children[slot].bounds_max, inverse_extent);
                if (area > largest)
                {
                    selected = slot;
                    largest = area;
                }
            }
        }
        if (selected == kRadeonLeaf)
        {
            break;
        }
        const uint child_index = children[selected].index;
        spare[count - 2] = child_index;
        original_cost += largest;
        const RadeonBvhNode node = gNodes[child_index];
        children[selected] = makeTreeletChild(node.left_child, node.left_min_or_v0, node.left_max_or_v1);
        children[count++] = makeTreeletChild(node.right_child, node.right_min_or_v2, node.right_max_or_v3);
    }
    if (count == 2 || !isfinite(original_cost))
    {
        return false;
    }

    // Enumerate all root partitions, with bit zero in the left branch to
    // remove symmetric duplicates. This covers all 3 or 15 binary topologies.
    const uint full_mask = (1u << count) - 1;
    float best_cost = original_cost;
    uint best_left = 0;
    uint best_left_pair = 0;
    uint best_right_pair = 0;
    for (uint left = 1; left < full_mask; left += 2)
    {
        const uint right = full_mask ^ left;
        uint left_pair, right_pair;
        const float cost = branchCost(children, left, inverse_extent, left_pair) +
            branchCost(children, right, inverse_extent, right_pair);
        if (cost < best_cost)
        {
            best_cost = cost;
            best_left = left;
            best_left_pair = left_pair;
            best_right_pair = right_pair;
        }
    }
    if (best_left == 0 || best_cost >= original_cost * (1.0 - 1e-6))
    {
        return false;
    }

    uint next_spare = 0;
    const TreeletChild left = emitBranch(children, best_left, best_left_pair, spare, next_spare);
    const TreeletChild right = emitBranch(children, full_mask ^ best_left, best_right_pair, spare, next_spare);
    writeTreeletNode(index, left, right);
    return true;
}

[numthreads(128, 1, 1)]
void computeShader(uint3 id : SV_DispatchThreadID)
{
    uint index = gFirstNode + id.x;
    if (index >= gInternalCount)
    {
        return;
    }
#ifdef TREELET_INIT
    const RadeonBvhNode node = gNodes[index];
    const uint leaf_children = uint(node.left_child >= gInternalCount) + uint(node.right_child >= gInternalCount);
    // Keep the initial leaf count immutable while the low bits collect
    // arrivals. A late-starting thread must not inspect an already rotated node.
    gArrivals[index] = leaf_children << kLeafCountShift;
#else
    uint previous;
    InterlockedOr(gArrivals[index], 0, previous);
    const uint leaf_children = previous >> kLeafCountShift;
    if (leaf_children == 0)
    {
        return;
    }
    InterlockedAdd(gArrivals[index], leaf_children, previous);
    if ((previous & kArrivalMask) + leaf_children != 2)
    {
        return;
    }
    while (true)
    {
        // Only the last arriving child works on a treelet. All its descendants
        // have completed, and no ancestor can change it until it publishes.
        DeviceMemoryBarrier();
        const uint parent = gNodes[index].unused0;
        const bool changed = optimizeTreelet(index);
#ifdef TREELET_BUILD_STATS
        const uint wave_changed = WaveActiveCountBits(changed);
        if (WaveIsFirstLane() && wave_changed != 0)
        {
            InterlockedAdd(gCounters[5], wave_changed);
        }
#endif
        if (index == 0)
        {
#ifdef TREELET_BUILD_STATS
            InterlockedAdd(gCounters[6], 1);
#endif
            return;
        }
        DeviceMemoryBarrier();
        index = parent;
        InterlockedAdd(gArrivals[index], 1, previous);
        if ((previous & kArrivalMask) != 1)
        {
            return;
        }
    }
#endif
}
