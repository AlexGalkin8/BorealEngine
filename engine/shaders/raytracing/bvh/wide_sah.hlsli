#ifndef BOREAL_WIDE_SAH_HLSLI
#define BOREAL_WIDE_SAH_HLSLI

#ifdef WIDE_SHARED_BUILD
struct SahChoice
{
    float cost;
    uint nodes;
    uint split;
};

float sahArea(float3 bounds_min, float3 bounds_max, float inverse_extent)
{
    const float3 extent = max(bounds_max * 0.5 - bounds_min * 0.5, 0.0) * inverse_extent;
    const float area = extent.x * extent.y + extent.x * extent.z + extent.y * extent.z;
    return isfinite(area) ? area : 0.0;
}

SahWidePlan sahLeaf(float cost, uint triangle_count)
{
    SahWidePlan result = (SahWidePlan)0;
    result.costs_or_layout = asuint(cost);
    result.arrivals_or_triangles = triangle_count;
    return result;
}

SahWidePlan sahChildPlan(uint index, float3 bounds_min, float3 bounds_max, float inverse_extent)
{
    if (index >= gInternalCount)
    {
        return sahLeaf(sahArea(bounds_min, bounds_max, inverse_extent), 1);
    }
    return gSahPlans[index];
}

bool sahBetter(SahChoice a, SahChoice b)
{
    return a.cost < b.cost || (a.cost == b.cost && a.nodes < b.nodes);
}

SahChoice sahSplit(SahWidePlan left, SahWidePlan right, uint budget)
{
    SahChoice best;
    best.cost = 3.402823466e+38;
    best.nodes = kWideInvalid;
    best.split = 1;
    for (uint left_budget = 1; left_budget < budget; ++left_budget)
    {
        const uint right_budget = budget - left_budget;
        SahChoice candidate;
        candidate.cost = asfloat(left.costs_or_layout[left_budget - 1]) +
            asfloat(right.costs_or_layout[right_budget - 1]);
        candidate.nodes = left.node_counts[left_budget - 1] + right.node_counts[right_budget - 1];
        candidate.split = left_budget;
        if (sahBetter(candidate, best))
        {
            best = candidate;
        }
    }
    return best;
}

SahWidePlan computeSahPlan(RadeonBvhNode node, float inverse_extent)
{
    const float area = sahArea(min(node.left_min_or_v0, node.right_min_or_v2),
        max(node.left_max_or_v1, node.right_max_or_v3), inverse_extent);
    const bool left_leaf = node.left_child >= gInternalCount;
    const bool right_leaf = node.right_child >= gInternalCount;
    if (left_leaf && right_leaf)
    {
        // Preserve the existing maximal two-triangle leaf clusters.
        return sahLeaf(2.0 * area, 2);
    }
    const SahWidePlan left = sahChildPlan(node.left_child, node.left_min_or_v0, node.left_max_or_v1, inverse_extent);
    const SahWidePlan right = sahChildPlan(node.right_child, node.right_min_or_v2, node.right_max_or_v3, inverse_extent);

    // An emitted wide node pays for one node test and a forest of up to four
    // children. A larger reference budget can either keep that node or split it.
    const SahChoice expanded = sahSplit(left, right, 4);
    SahChoice keep;
    keep.cost = area + expanded.cost;
    keep.nodes = 1 + expanded.nodes;
    keep.split = 0;
    SahWidePlan result = (SahWidePlan)0;
    result.costs_or_layout.x = asuint(keep.cost);
    result.node_counts.x = keep.nodes;
    result.splits = expanded.split;
    result.arrivals_or_triangles = left.arrivals_or_triangles + right.arrivals_or_triangles;
    for (uint budget = 2; budget <= 4; ++budget)
    {
        SahChoice choice = expanded;
        if (budget != 4)
        {
            choice = sahSplit(left, right, budget);
        }
        if (!sahBetter(choice, keep))
        {
            choice = keep;
        }
        result.costs_or_layout[budget - 1] = asuint(choice.cost);
        result.node_counts[budget - 1] = choice.nodes;
        result.splits |= choice.split << ((budget - 1) * 2);
    }
    return result;
}

void buildSahPlan(uint index)
{
    if (index >= gInternalCount)
    {
        return;
    }
    RadeonBvhNode node = gBinaryNodes[index];
    const uint leaf_children = uint(node.left_child >= gInternalCount) + uint(node.right_child >= gInternalCount);
    if (leaf_children == 0)
    {
        return;
    }
    uint previous;
    InterlockedAdd(gSahPlans[index].arrivals_or_triangles, leaf_children, previous);
    if (previous + leaf_children != 2)
    {
        return;
    }

    const RadeonBvhNode root = gBinaryNodes[0];
    const float3 extent = max(root.left_max_or_v1, root.right_max_or_v3) * 0.5 -
        min(root.left_min_or_v0, root.right_min_or_v2) * 0.5;
    const float inverse_extent = rcp(max(max(max(extent.x, extent.y), extent.z), 1e-18));
    while (true)
    {
        // The last arriving child owns the parent. Publish each completed plan
        // before signaling its parent, and acquire the other child's writes.
        DeviceMemoryBarrier();
        const SahWidePlan plan = computeSahPlan(node, inverse_extent);
        gSahPlans[index].costs_or_layout = plan.costs_or_layout;
        gSahPlans[index].node_counts = plan.node_counts;
        gSahPlans[index].splits = plan.splits;
        // Both children have arrived. Reuse the completion counter for the
        // subtree's primitive count before notifying the next parent.
        gSahPlans[index].arrivals_or_triangles = plan.arrivals_or_triangles;
        if (index == 0)
        {
            // Keep the original arena capacity; an exceptional optimal tree
            // exceeding it uses the fixed-depth builder for this geometry.
            const uint capacity = max(1u, (gInternalCount * 2u + 1u) / 3u);
            gNextChild[4] = plan.node_counts.x <= capacity ? kSahPlanReady : kSahPlanCapacityFallback;
            return;
        }
        DeviceMemoryBarrier();
        index = node.unused0;
        InterlockedAdd(gSahPlans[index].arrivals_or_triangles, 1, previous);
        if (previous != 1)
        {
            return;
        }
        node = gBinaryNodes[index];
    }
}

uint sahForestSplit(uint splits, uint budget)
{
    return budget == 1 ? 0 : (splits >> ((budget - 1) * 2)) & 3u;
}

bool usesSahPlan()
{
    return gNextChild[4] == kSahPlanReady;
}

uint getSahFrontier(uint index, out RadeonWideChild children[kWideWidth])
{
    const RadeonBvhNode root = gBinaryNodes[index];
    const uint root_split = gSahPlans[index].splits & 3u;
    uint budgets[kWideWidth];
    children[0] = makeChild(root.left_child, root.left_min_or_v0, root.left_max_or_v1);
    children[1] = makeChild(root.right_child, root.right_min_or_v2, root.right_max_or_v3);
    budgets[0] = root_split;
    budgets[1] = 4 - root_split;
    uint count = 2;
    for (uint slot = 0; slot < count; ++slot)
    {
        while (children[slot].address < gInternalCount && budgets[slot] > 1)
        {
            const uint child_index = children[slot].address;
            const uint split = sahForestSplit(gSahPlans[child_index].splits, budgets[slot]);
            if (split == 0)
            {
                break;
            }
            const RadeonBvhNode node = gBinaryNodes[child_index];
            children[slot] = makeChild(node.left_child, node.left_min_or_v0, node.left_max_or_v1);
            children[count] = makeChild(node.right_child, node.right_min_or_v2, node.right_max_or_v3);
            budgets[count++] = budgets[slot] - split;
            budgets[slot] = split;
        }
    }
    return count;
}

bool isSahWideRoot(uint index)
{
    // A node is emitted if its assigned forest budget keeps it as one reference.
    // Compose the parent budget mappings upwards to avoid a serial top-down pass.
    const uint splits = gSahPlans[index].splits;
    uint keep_mask = 1;
    for (uint budget = 2; budget <= 4; ++budget)
    {
        keep_mask |= uint(sahForestSplit(splits, budget) == 0) << (budget - 1);
    }
    while (index != 0 && keep_mask != 0 && keep_mask != 15)
    {
        const uint parent = gBinaryNodes[index].unused0;
        const bool left = gBinaryNodes[parent].left_child == index;
        const uint parent_splits = gSahPlans[parent].splits;
        uint parent_mask = 0;
        [unroll]
        for (uint budget = 1; budget <= 4; ++budget)
        {
            const uint forest_split = sahForestSplit(parent_splits, budget);
            const uint left_budget = forest_split == 0 ? parent_splits & 3u : forest_split;
            const uint total_budget = forest_split == 0 ? 4 : budget;
            const uint child_budget = left ? left_budget : total_budget - left_budget;
            parent_mask |= ((keep_mask >> (child_budget - 1)) & 1u) << (budget - 1);
        }
        keep_mask = parent_mask;
        index = parent;
    }
    return (keep_mask & 1u) != 0;
}
#endif

#endif // BOREAL_WIDE_SAH_HLSLI
