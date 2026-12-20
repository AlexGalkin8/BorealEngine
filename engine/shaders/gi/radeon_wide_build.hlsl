#include "gi/radeon_bvh_layout.hlsli"
#include "gi/radeon_wide_bvh.hlsli"

// Collapse two binary levels, preserving every original child bound and triangle.
static const uint kWideLevels = 2;

cbuffer WideBuildConstants : register(b0)
{
    uint gInternalCount;
    uint gFirstNode;
#ifdef WIDE_SHARED_BUILD
    uint gGeometryIndex;
#endif
}

StructuredBuffer<RadeonBvhNode> gBinaryNodes : register(t0);
RWStructuredBuffer<uint> gAddresses : register(u0);
#if defined(WIDE_SHARED_BUILD)
RWStructuredBuffer<RadeonCompactWideNode> gCompressedNodes : register(u1);
#else
RWStructuredBuffer<RadeonCompressedWideNode> gCompressedNodes : register(u1);
#endif
RWStructuredBuffer<uint> gNextChild : register(u2);
#ifdef WIDE_SAH_BUILD
static const bool kSahAdaptiveLeaves = false;
static const uint kSahPlanReady = 1;
static const uint kSahPlanCapacityFallback = 2;
static const uint kSahPlanIncomplete = 3;

// Costs for representing a binary subtree with at most one to four references.
// Counts break cost ties in favor of the more compact wide hierarchy.
struct SahWidePlan
{
    // The cost bits are dead after SAH planning. The layout pass reuses them
    // for the wide parent and the relative child-group offsets.
    uint4 costs_or_layout;
    uint4 node_counts;
    uint splits;
    uint arrivals_or_triangles;
};

globallycoherent RWStructuredBuffer<SahWidePlan> gSahPlans : register(u5);
#endif
#ifdef WIDE_SHARED_BUILD
RWStructuredBuffer<RadeonSharedWideGeometry> gGeometries : register(u4);

void writeRootAddress(uint address)
{
    const RadeonBvhNode root = gBinaryNodes[0];
    gGeometries[gGeometryIndex].root_address = address;
    if (root.left_child == kWideInvalid)
    {
        gGeometries[gGeometryIndex].bounds_min = min(root.left_min_or_v0, min(root.left_max_or_v1, root.right_min_or_v2));
        gGeometries[gGeometryIndex].bounds_max = max(root.left_min_or_v0, max(root.left_max_or_v1, root.right_min_or_v2));
    }
    else
    {
        gGeometries[gGeometryIndex].bounds_min = min(root.left_min_or_v0, root.right_min_or_v2);
        gGeometries[gGeometryIndex].bounds_max = max(root.left_max_or_v1, root.right_max_or_v3);
    }
}
#endif

void writeWideAddress(uint index, uint address)
{
    gAddresses[index] = address;
#ifdef WIDE_SHARED_BUILD
    if (index == 0)
    {
        writeRootAddress(address);
    }
#endif
}
#ifdef WIDE_LEAF_CLUSTERS
RWStructuredBuffer<RadeonWideTriangle> gTriangles : register(u3);

void emitTriangle(uint destination, uint binary_index)
{
    const RadeonBvhNode leaf = gBinaryNodes[binary_index];
    RadeonWideTriangle packed_triangle;
    packed_triangle.v0_primitive = uint4(asuint(leaf.left_min_or_v0), leaf.right_child);
    packed_triangle.v1 = leaf.left_max_or_v1;
    packed_triangle.v2 = leaf.right_min_or_v2;
    gTriangles[destination] = packed_triangle;
}

// Expanding at most WIDE_LEAF_CLUSTERS - 1 binary nodes bounds the work even for deep subtrees.
uint collectCluster(uint index, out uint leaves[WIDE_LEAF_CLUSTERS])
{
    leaves[0] = index;
    uint count = 1;
    for (uint slot = 0; slot < count; ++slot)
    {
        while (leaves[slot] < gInternalCount)
        {
            if (count == WIDE_LEAF_CLUSTERS)
            {
                return 0;
            }
            const RadeonBvhNode node = gBinaryNodes[leaves[slot]];
            leaves[slot] = node.left_child;
            leaves[count++] = node.right_child;
        }
    }
    return count;
}

bool isClusterRoot(uint index)
{
#ifdef WIDE_EMIT
    return isWideCluster(gAddresses[index]);
#else
    uint leaves[WIDE_LEAF_CLUSTERS];
    return collectCluster(index, leaves) != 0;
#endif
}
#endif

RadeonWideChild makeChild(uint index, float3 bounds_min, float3 bounds_max)
{
    RadeonWideChild child;
    child.address = index;
    child.bounds_min = bounds_min;
    child.bounds_max = bounds_max;
    child.padding = 0;
    return child;
}

uint getFixedFrontier(uint index, out RadeonWideChild children[kWideWidth])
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
            if (children[slot].address < gInternalCount
#ifdef WIDE_LEAF_CLUSTERS
                && !isClusterRoot(children[slot].address)
#endif
                )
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

#ifdef WIDE_SAH_BUILD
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
    const bool can_make_leaf = left_leaf && right_leaf;
    if (can_make_leaf && !kSahAdaptiveLeaves)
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
    uint root_split = expanded.split;
    if (can_make_leaf)
    {
        SahChoice leaf;
        leaf.cost = 2.0 * area;
        leaf.nodes = 0;
        leaf.split = 0;
        if (sahBetter(leaf, keep))
        {
            keep = leaf;
            root_split = 0;
        }
    }
    SahWidePlan result = (SahWidePlan)0;
    result.costs_or_layout.x = asuint(keep.cost);
    result.node_counts.x = keep.nodes;
    result.splits = root_split;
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

uint getFrontier(uint index, out RadeonWideChild children[kWideWidth])
{
#ifdef WIDE_SAH_BUILD
    if (usesSahPlan())
    {
        return getSahFrontier(index, children);
    }
#endif
    return getFixedFrontier(index, children);
}

#ifdef WIDE_SHARED_BUILD
uint3 compactWideGridExponents(float3 extent)
{
    const uint3 bits = asuint(extent / 254.0);
    uint3 exponents = (bits >> 23) & 255u;
    exponents += uint3((bits & 0x007fffffu) != 0);
    return max(exponents, uint3(extent > 0.0));
}

bool compactChildLess(RadeonWideChild a, RadeonWideChild b, uint axis)
{
    const precise float a_center = a.bounds_min[axis] * 0.5 + a.bounds_max[axis] * 0.5;
    const precise float b_center = b.bounds_min[axis] * 0.5 + b.bounds_max[axis] * 0.5;
    return a_center < b_center || (a_center == b_center && a.address < b.address);
}

uint orderCompactFrontier(inout RadeonWideChild children[kWideWidth], uint count)
{
    float3 center_min = children[0].bounds_min * 0.5 + children[0].bounds_max * 0.5;
    float3 center_max = center_min;
    for (uint slot = 1; slot < count; ++slot)
    {
        const float3 center = children[slot].bounds_min * 0.5 + children[slot].bounds_max * 0.5;
        center_min = min(center_min, center);
        center_max = max(center_max, center);
    }
    const float3 extent = center_max - center_min;
    if (!all(isfinite(extent)) || any(extent < 0.0))
    {
        return 0;
    }
    const uint smallest = extent.x <= extent.y && extent.x <= extent.z ? 0 : (extent.y <= extent.z ? 1 : 2);
    const uint largest = extent.x >= extent.y && extent.x >= extent.z ? 0 : (extent.y >= extent.z ? 1 : 2);
    const uint first_axis = count == 2 ? largest : (smallest == 2 ? 0 : smallest + 1);
    const uint second_axis = first_axis == 2 ? 0 : first_axis + 1;

    // Place the lower and upper pairs on the second axis, then order each
    // pair on the first axis. Slot bits describe the two projected quadrants.
    const uint sort_axis = count == 2 ? first_axis : second_axis;
    for (uint slot = 1; slot < count; ++slot)
    {
        const RadeonWideChild child = children[slot];
        uint destination = slot;
        while (destination != 0 && compactChildLess(child, children[destination - 1], sort_axis))
        {
            children[destination] = children[destination - 1];
            --destination;
        }
        children[destination] = child;
    }
    if (count > 2 && compactChildLess(children[1], children[0], first_axis))
    {
        const RadeonWideChild child = children[0];
        children[0] = children[1];
        children[1] = child;
    }
    if (count == 4 && compactChildLess(children[3], children[2], first_axis))
    {
        const RadeonWideChild child = children[2];
        children[2] = children[3];
        children[3] = child;
    }
    return first_axis;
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
RadeonCompactWideNode compressNode(RadeonWideChild children[kWideWidth], uint count, uint order_axis)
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
    // Bit 27 of each base stores the axis selector; the top nibble holds a mask.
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
    result.bases_min_xy.x |= (order_axis & 1u) << 27;
    result.bases_min_xy.y |= (order_axis & 2u) << 26;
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

#ifdef WIDE_DEPTH_FIRST_LAYOUT
uint sahFrontierTriangles(uint index)
{
    if (index >= gInternalCount)
    {
        return 1;
    }
    return (gSahPlans[index].splits & 3u) == 0 ? 2 : 0;
}

void linkDepthFirstChildren(uint index)
{
    if (index >= gInternalCount || !usesSahPlan() || !isSahWideRoot(index) ||
        (gSahPlans[index].splits & 3u) == 0)
    {
        return;
    }

    RadeonWideChild children[kWideWidth];
    const uint count = getSahFrontier(index, children);
    if (kOctantAwareTraversal)
    {
        orderCompactFrontier(children, count);
    }

    uint node_offset = 0;
    uint triangle_offset = 0;
    uint internal_mask = 0;
    for (uint slot = 0; slot < count; ++slot)
    {
        const uint triangles = sahFrontierTriangles(children[slot].address);
        internal_mask |= uint(triangles == 0) << slot;
        triangle_offset += triangles;
    }
    node_offset = countbits(internal_mask);
    // Allocate immediate siblings together, followed by the descendants of
    // each internal child in frontier order. Each subtree owns a disjoint run.
    for (uint slot = 0; slot < count; ++slot)
    {
        if ((internal_mask & (1u << slot)) != 0)
        {
            const uint child = children[slot].address;
            gSahPlans[child].costs_or_layout = uint4(index, node_offset, triangle_offset, 0);
            node_offset += gSahPlans[child].node_counts.x - 1;
            triangle_offset += gSahPlans[child].arrivals_or_triangles;
        }
    }
}

uint2 depthFirstGroupBase(uint index)
{
    uint2 base = uint2(1, 0);
    // The root occupies node zero. Relative offsets along the emitted wide
    // parent chain give the absolute bases without a serial traversal.
    while (index != 0)
    {
        const uint4 link = gSahPlans[index].costs_or_layout;
        base += link.yz;
        index = link.x;
    }
    return base;
}
#endif

#if defined(WIDE_CONTIGUOUS_CHILDREN) && !defined(WIDE_EMIT)
void allocateContiguousChildren(uint index)
{
    if (index >= gInternalCount)
    {
        return;
    }

    uint leaves[WIDE_LEAF_CLUSTERS];
    bool planned = false;
    uint cluster_count = 0;
#ifdef WIDE_SAH_BUILD
    planned = usesSahPlan();
    if (planned)
    {
        if (!isSahWideRoot(index))
        {
            gAddresses[index] = kWideInvalid;
            return;
        }
        // A zero root split selects a two-triangle leaf in the optimal plan.
        cluster_count = (gSahPlans[index].splits & 3u) == 0 ? 2 : 0;
    }
#endif
    if (!planned)
    {
        cluster_count = collectCluster(index, leaves);
    }
    if (cluster_count != 0)
    {
        if (index == 0)
        {
            // A BLAS consisting solely of a leaf cluster has no wide parent.
            writeWideAddress(0, encodeWideCluster(0, cluster_count));
            InterlockedAdd(gNextChild[1], cluster_count);
        }
        else if (!planned && collectCluster(gBinaryNodes[index].unused0, leaves) != 0)
        {
            gAddresses[index] = kWideInvalid;
        }
        // A maximal leaf cluster is assigned by its wide parent.
        return;
    }
    if (!planned && !isWideRoot(index))
    {
        gAddresses[index] = kWideInvalid;
        return;
    }

    RadeonWideChild children[kWideWidth];
    const uint count = getFrontier(index, children);
#ifdef WIDE_SHARED_BUILD
    if (kOctantAwareTraversal)
    {
        orderCompactFrontier(children, count);
    }
#endif
    uint child_triangle_counts[kWideWidth];
    uint child_node_counts[kWideWidth];
    uint node_count = index == 0 ? 1 : 0;
    uint triangle_count = 0;
    for (uint slot = 0; slot < count; ++slot)
    {
        const uint child_index = children[slot].address;
        uint triangles = 0;
        if (child_index >= gInternalCount)
        {
            triangles = 1;
        }
#ifdef WIDE_SAH_BUILD
        else if (planned)
        {
            triangles = (gSahPlans[child_index].splits & 3u) == 0 ? 2 : 0;
        }
#endif
        else
        {
            triangles = collectCluster(child_index, leaves);
        }
        child_triangle_counts[slot] = triangles;
        child_node_counts[slot] = 0;
        if (triangles != 0)
        {
            triangle_count += triangles;
        }
        else
        {
            RadeonWideChild child_frontier[kWideWidth];
            child_node_counts[slot] = getFrontier(child_index, child_frontier);
            ++node_count;
        }
    }

    // Allocate each parent's entire child group as a range. Wave aggregation
    // combines multiple independent ranges without interleaving their records.
    const uint wave_nodes = WaveActiveSum(node_count);
    const uint wave_triangles = WaveActiveSum(triangle_count);
    uint node_base = 0;
    uint triangle_base = 0;
    if (WaveIsFirstLane())
    {
        if (wave_nodes != 0)
        {
            InterlockedAdd(gNextChild[0], wave_nodes, node_base);
        }
        if (wave_triangles != 0)
        {
            InterlockedAdd(gNextChild[1], wave_triangles, triangle_base);
        }
    }
    node_base = WaveReadLaneFirst(node_base) + WavePrefixSum(node_count);
    triangle_base = WaveReadLaneFirst(triangle_base) + WavePrefixSum(triangle_count);
#ifdef WIDE_DEPTH_FIRST_LAYOUT
    if (planned)
    {
        const uint2 base = depthFirstGroupBase(index);
        node_base = base.x;
        triangle_base = base.y;
    }
#endif
#ifdef WIDE_BUILD_STATS
    const uint wave_links = WaveActiveSum(count);
    if (WaveIsFirstLane())
    {
        InterlockedAdd(gNextChild[2], wave_links);
    }
#endif
    if (index == 0)
    {
#ifdef WIDE_DEPTH_FIRST_LAYOUT
        if (planned)
        {
            writeWideAddress(0, encodeWideNode(0, count));
        }
        else
#endif
        writeWideAddress(0, encodeWideNode(node_base++, count));
    }
    for (uint slot = 0; slot < count; ++slot)
    {
        const uint child_index = children[slot].address;
        const uint triangles = child_triangle_counts[slot];
        if (triangles != 0)
        {
            gAddresses[child_index] = encodeWideCluster(triangle_base, triangles);
            triangle_base += triangles;
        }
        else
        {
            gAddresses[child_index] = encodeWideNode(node_base++, child_node_counts[slot]);
        }
    }
}
#endif

[numthreads(128, 1, 1)]
void computeShader(uint3 id : SV_DispatchThreadID)
{
    const uint index = gFirstNode + id.x;
#if defined(WIDE_SAH_INIT)
    if (index < gInternalCount)
    {
        gSahPlans[index].arrivals_or_triangles = 0;
        if (index == 0)
        {
            gNextChild[4] = kSahPlanIncomplete;
        }
    }
#elif defined(WIDE_SAH_PLAN)
    buildSahPlan(index);
#elif defined(WIDE_DEPTH_FIRST_LINKS)
    linkDepthFirstChildren(index);
#elif defined(WIDE_EMIT)
#ifdef WIDE_LEAF_CLUSTERS
    if (gInternalCount == 0 && index == 0)
    {
        emitTriangle(0, 0);
        return;
    }
#endif
    if (index >= gInternalCount)
    {
        return;
    }
#if defined(WIDE_SAH_BUILD) && defined(WIDE_BUILD_STATS)
    if (index == 0 && usesSahPlan() &&
        (gNextChild[0] != gSahPlans[0].node_counts.x || gNextChild[1] != gInternalCount + 1))
    {
        InterlockedAdd(gNextChild[3], 1);
    }
#endif
    if (gAddresses[index] == kWideInvalid)
    {
        return;
    }
#ifdef WIDE_LEAF_CLUSTERS
    const uint address = gAddresses[index];
    if (isWideCluster(address))
    {
        uint leaves[WIDE_LEAF_CLUSTERS];
        const uint count = collectCluster(index, leaves);
        const uint base = (address & ~kWideClusterTag) >> kWideCountBits;
        for (uint slot = 0; slot < count; ++slot)
        {
            emitTriangle(base + slot, leaves[slot]);
        }
        return;
    }
#endif
    RadeonWideChild children[kWideWidth];
    const uint count = getFrontier(index, children);
#ifdef WIDE_SHARED_BUILD
    uint order_axis = 0;
    if (kOctantAwareTraversal)
    {
        order_axis = orderCompactFrontier(children, count);
    }
#endif
    const uint base = gAddresses[index] >> kWideCountBits;
#if defined(WIDE_LEAF_CLUSTERS) && !defined(WIDE_CONTIGUOUS_CHILDREN)
    // Singleton leaves also use the packed layout so traversal has one leaf path.
    uint singleton_count = 0;
    for (uint slot = 0; slot < count; ++slot)
    {
        singleton_count += children[slot].address >= gInternalCount ? 1 : 0;
    }
    const uint wave_singletons = WaveActiveSum(singleton_count);
    uint singleton_base = 0;
    if (WaveIsFirstLane() && wave_singletons != 0)
    {
        InterlockedAdd(gNextChild[1], wave_singletons, singleton_base);
    }
    singleton_base = WaveReadLaneFirst(singleton_base) + WavePrefixSum(singleton_count);
#endif
    for (uint slot = 0; slot < count; ++slot)
    {
        RadeonWideChild child = children[slot];
        if (child.address >= gInternalCount)
        {
#if defined(WIDE_CONTIGUOUS_CHILDREN)
            const uint binary_index = child.address;
            child.address = gAddresses[binary_index];
            emitTriangle((child.address & ~kWideClusterTag) >> kWideCountBits, binary_index);
#elif defined(WIDE_LEAF_CLUSTERS)
            emitTriangle(singleton_base, child.address);
            child.address = encodeWideCluster(singleton_base, 1);
            ++singleton_base;
#else
            child.address = encodeWideLeaf(child.address);
#endif
        }
        else
        {
            child.address = gAddresses[child.address];
        }
        children[slot] = child;
    }
#ifdef WIDE_SHARED_BUILD
    const RadeonCompactWideNode compressed = compressNode(children, count, order_axis);
#else
    const RadeonCompressedWideNode compressed = compressNode(children, count);
#endif
#if defined(WIDE_CONTIGUOUS_CHILDREN) && defined(WIDE_BUILD_STATS)
    // Validate the final addresses, including the contiguous runs of triangle clusters.
    uint next_node = kWideInvalid;
    uint next_triangle = kWideInvalid;
#ifdef WIDE_DEPTH_FIRST_LAYOUT
    if (usesSahPlan())
    {
        const uint2 expected = depthFirstGroupBase(index);
        next_node = expected.x;
        next_triangle = expected.y;
    }
#endif
    bool valid = true;
    for (uint slot = 0; slot < count; ++slot)
    {
        const uint address = children[slot].address;
        valid = valid && address != kWideInvalid;
#ifdef WIDE_SHARED_BUILD
        valid = valid && decodeCompactWideAddress(compressed, slot) == address;
#endif
        if (isWideCluster(address))
        {
            const uint first = (address & ~kWideClusterTag) >> kWideCountBits;
            valid = valid && (next_triangle == kWideInvalid || first == next_triangle);
            next_triangle = first + (address & kWideCountMask) + 1;
        }
        else
        {
            const uint first = address >> kWideCountBits;
            valid = valid && (next_node == kWideInvalid || first == next_node);
            next_node = first + 1;
        }
    }
    const uint wave_violations = WaveActiveCountBits(!valid);
    if (WaveIsFirstLane() && wave_violations != 0)
    {
        InterlockedAdd(gNextChild[3], wave_violations);
    }
#endif
    gCompressedNodes[base] = compressed;
#else
    if (gInternalCount == 0)
    {
        if (index == 0)
        {
#ifdef WIDE_LEAF_CLUSTERS
            writeWideAddress(0, encodeWideCluster(0, 1));
#else
            writeWideAddress(0, encodeWideLeaf(0));
#endif
        }
        return;
    }
#ifdef WIDE_CONTIGUOUS_CHILDREN
    allocateContiguousChildren(index);
#else
    uint count = 0;
#ifdef WIDE_LEAF_CLUSTERS
    uint cluster_count = 0;
    bool inside_cluster = false;
    if (index < gInternalCount)
    {
        uint leaves[WIDE_LEAF_CLUSTERS];
        cluster_count = collectCluster(index, leaves);
        // Only maximal subtrees own triangles. The parent also fits if any ancestor fits.
        if (cluster_count != 0 && index != 0 && collectCluster(gBinaryNodes[index].unused0, leaves) != 0)
        {
            inside_cluster = true;
            cluster_count = 0;
        }
    }
#endif
    if (index < gInternalCount)
    {
        if (
#ifdef WIDE_LEAF_CLUSTERS
            cluster_count == 0 && !inside_cluster &&
#endif
            isWideRoot(index))
        {
            RadeonWideChild children[kWideWidth];
            count = getFrontier(index, children);
        }
    }
    const uint allocation_count = count == 0 ? 0 : 1;
#ifdef WIDE_BUILD_STATS
    const uint wave_extra = WaveActiveSum(count);
    if (WaveIsFirstLane() && wave_extra != 0)
    {
        InterlockedAdd(gNextChild[2], wave_extra);
    }
#endif
    const uint wave_count = WaveActiveSum(allocation_count);
    uint wave_base = 0;
    if (WaveIsFirstLane() && wave_count != 0)
    {
        InterlockedAdd(gNextChild[0], wave_count, wave_base);
    }
    wave_base = WaveReadLaneFirst(wave_base);
    const uint offset = WavePrefixSum(allocation_count);
#ifdef WIDE_LEAF_CLUSTERS
    const uint wave_triangles = WaveActiveSum(cluster_count);
    uint triangle_base = 0;
    if (WaveIsFirstLane() && wave_triangles != 0)
    {
        InterlockedAdd(gNextChild[1], wave_triangles, triangle_base);
    }
    triangle_base = WaveReadLaneFirst(triangle_base) + WavePrefixSum(cluster_count);
#endif
    if (index < gInternalCount)
    {
#ifdef WIDE_LEAF_CLUSTERS
        if (cluster_count != 0)
        {
            writeWideAddress(index, encodeWideCluster(triangle_base, cluster_count));
            return;
        }
#endif
        writeWideAddress(index, count == 0 ? kWideInvalid : encodeWideNode(wave_base + offset, count));
    }
#endif
#endif
}
