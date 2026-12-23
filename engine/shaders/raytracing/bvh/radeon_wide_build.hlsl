#include "raytracing/bvh/radeon_bvh_layout.hlsli"
#include "raytracing/bvh/radeon_wide_bvh.hlsli"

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
#ifdef WIDE_SHARED_BUILD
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

#include "raytracing/bvh/wide_sah.hlsli"

uint getFrontier(uint index, out RadeonWideChild children[kWideWidth])
{
#ifdef WIDE_SHARED_BUILD
    if (usesSahPlan())
    {
        return getSahFrontier(index, children);
    }
#endif
    return getFixedFrontier(index, children);
}

#include "raytracing/bvh/wide_compression.hlsli"

#include "raytracing/bvh/wide_layout.hlsli"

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
#if defined(WIDE_SHARED_BUILD) && defined(WIDE_BUILD_STATS)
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
    const uint base = gAddresses[index] >> kWideCountBits;
#if defined(WIDE_LEAF_CLUSTERS) && !defined(WIDE_SHARED_BUILD)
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
#if defined(WIDE_SHARED_BUILD)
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
    const RadeonCompactWideNode compressed = compressNode(children, count);
#else
    const RadeonCompressedWideNode compressed = compressNode(children, count);
#endif
#if defined(WIDE_SHARED_BUILD) && defined(WIDE_BUILD_STATS)
    // Validate the final addresses, including the contiguous runs of triangle clusters.
    uint next_node = kWideInvalid;
    uint next_triangle = kWideInvalid;
    if (usesSahPlan())
    {
        const uint2 expected = depthFirstGroupBase(index);
        next_node = expected.x;
        next_triangle = expected.y;
    }
    bool valid = true;
    for (uint slot = 0; slot < count; ++slot)
    {
        const uint address = children[slot].address;
        valid = valid && address != kWideInvalid;
        valid = valid && decodeCompactWideAddress(compressed, slot) == address;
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
#ifdef WIDE_SHARED_BUILD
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
