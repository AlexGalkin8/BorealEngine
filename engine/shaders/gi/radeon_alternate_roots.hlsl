#include "gi/radeon_bvh_layout.hlsli"
#ifdef SHARED_WIDE_ROOTS
#include "gi/radeon_wide_bvh.hlsli"
#endif

// Rebuild the top hierarchy from bounded BLAS subtrees. Every selected subtree
// references the same shared BLAS storage and retains its original hit identity.
cbuffer AlternateRootConstants : register(b0)
{
    uint gOriginalTopCount;
    uint gFirstWorldInstance;
    uint gRootsPerBlas;
    uint gEntryCapacity;
#ifdef SHARED_DIRECT_ROOTS
    uint gSharedNodeBits;
#endif
}

struct Entry
{
    float3 bounds_min;
    uint node;
    float3 bounds_max;
    uint instance;
};

struct Task
{
    uint first;
    uint count;
    uint destination;
};

StructuredBuffer<SharedBlasInstance> gInstances : register(t0);
RWStructuredBuffer<RadeonBvhNode> gNodes : register(u0);
RWStructuredBuffer<Entry> gEntries : register(u1);
RWStructuredBuffer<uint> gCounts : register(u2);
#ifdef SHARED_WIDE_ROOTS
StructuredBuffer<RadeonCompactWideNode> gWideNodes : register(t2);
StructuredBuffer<RadeonSharedWideGeometry> gWideGeometries : register(t3);
#else
StructuredBuffer<RadeonBvhNode> gSharedBlas : register(t2);
#endif

static const uint kMaxRootsPerBlas = 16;
static const uint kBins = 8;
static const float kMaxFloat = 3.402823466e+38;

Entry makeEntry(uint node, float3 bounds_min, float3 bounds_max, uint instance = 0)
{
    Entry entry;
    entry.node = node;
    entry.bounds_min = bounds_min;
    entry.bounds_max = bounds_max;
    entry.instance = instance;
    return entry;
}

#ifdef SHARED_WIDE_ROOTS
RadeonCompactWideNode getWideBlasNode(Entry entry)
{
    // Compaction relocates node ranges while the original BLAS bounds and local root stay valid.
    const uint node_base = gInstances[entry.instance].padding.x;
    return gWideNodes[node_base + (entry.node >> kWideCountBits)];
}
#else
RadeonBvhNode getBlasNode(Entry entry)
{
    return gSharedBlas[gInstances[entry.instance].node_offset + entry.node];
}
#endif

float2 transformBoundsAxis(float3 bounds_min, float3 bounds_max, float4 row)
{
    const float3 a = row.xyz * bounds_min;
    const float3 b = row.xyz * bounds_max;
    const float3 lower = min(a, b);
    const float3 upper = max(a, b);
    // Bound rounding before translation cancels large local coordinates.
    const float3 magnitude = max(abs(a), abs(b));
    const float padding = 1e-6 * max(1.0, magnitude.x + magnitude.y + magnitude.z + abs(row.w));
    precise float2 bounds = float2(lower.x + lower.y + lower.z, upper.x + upper.y + upper.z) + row.w;
    return bounds + float2(-padding, padding);
}

Entry getRootEntry(uint node_index)
{
#ifdef SHARED_WIDE_ROOTS
    const uint instance = node_index;
    const RadeonSharedWideGeometry geometry = gWideGeometries[gInstances[instance].node_offset];
    Entry entry = makeEntry(geometry.root_address, geometry.bounds_min, geometry.bounds_max, instance);
#else
    const RadeonBvhNode node = gSharedBlas[gInstances[node_index].node_offset];
    const uint instance = node_index;
    node_index = 0;
    Entry entry;
    if (node.left_child == kRadeonLeaf)
    {
        entry = makeEntry(node_index, min(node.left_min_or_v0, min(node.left_max_or_v1, node.right_min_or_v2)),
            max(node.left_min_or_v0, max(node.left_max_or_v1, node.right_min_or_v2)), instance);
    }
    else
    {
        entry = makeEntry(node_index, min(node.left_min_or_v0, node.right_min_or_v2), max(node.left_max_or_v1, node.right_max_or_v3), instance);
    }
#endif
    if (instance < gFirstWorldInstance)
    {
        const SharedBlasInstance transform = gInstances[instance];
        const float2 x = transformBoundsAxis(entry.bounds_min, entry.bounds_max, transform.row0);
        const float2 y = transformBoundsAxis(entry.bounds_min, entry.bounds_max, transform.row1);
        const float2 z = transformBoundsAxis(entry.bounds_min, entry.bounds_max, transform.row2);
        entry.bounds_min = float3(x.x, y.x, z.x);
        entry.bounds_max = float3(x.y, y.y, z.y);
    }
    return entry;
}

float area(float3 bounds_min, float3 bounds_max)
{
    const float3 size = max(bounds_max - bounds_min, 0.0);
    return size.x * size.y + size.x * size.z + size.y * size.z;
}

void appendRoots(Entry root, inout uint entry_count)
{
    Entry frontier[kMaxRootsPerBlas];
    frontier[0] = root;
    uint count = 1;
    if (root.instance >= gFirstWorldInstance)
    {
        // Open the largest remaining internal box first. The resulting disjoint
        // subtrees partition the original BLAS without duplicating triangles.
        while (count < gRootsPerBlas)
        {
            uint selected = kRadeonLeaf;
            float largest = -1.0;
            for (uint i = 0; i < count; ++i)
            {
                const float size = area(frontier[i].bounds_min, frontier[i].bounds_max);
#ifdef SHARED_WIDE_ROOTS
                const uint children = (frontier[i].node & kWideCountMask) + 1;
                const bool can_split = !isWideCluster(frontier[i].node) && count + children - 1 <= gRootsPerBlas &&
                    !isUnboundedWideNode(getWideBlasNode(frontier[i]));
#else
                const RadeonBvhNode node = getBlasNode(frontier[i]);
                const bool can_split = node.left_child != kRadeonLeaf;
#endif
                if (can_split && size > largest)
                {
                    selected = i;
                    largest = size;
                }
            }
            if (selected == kRadeonLeaf)
            {
                break;
            }
            const uint instance = frontier[selected].instance;
#ifdef SHARED_WIDE_ROOTS
            const uint children = (frontier[selected].node & kWideCountMask) + 1;
            const RadeonCompactWideNode node = getWideBlasNode(frontier[selected]);
            for (uint i = 0; i < children; ++i)
            {
                const RadeonWideChild child = decodeCompressedChild(node, i);
                const Entry entry = makeEntry(child.address, child.bounds_min, child.bounds_max, instance);
                if (i == 0)
                {
                    frontier[selected] = entry;
                }
                else
                {
                    frontier[count++] = entry;
                }
            }
#else
            const RadeonBvhNode node = getBlasNode(frontier[selected]);
            frontier[selected] = makeEntry(node.left_child, node.left_min_or_v0, node.left_max_or_v1, instance);
            frontier[count++] = makeEntry(node.right_child, node.right_min_or_v2, node.right_max_or_v3, instance);
#endif
        }
    }
    if (entry_count + count > gEntryCapacity)
    {
        entry_count = gEntryCapacity + 1;
        return;
    }
    for (uint i = 0; i < count; ++i)
    {
        gEntries[entry_count++] = frontier[i];
    }
}


Entry rangeBounds(uint first, uint count)
{
    Entry result = makeEntry(kRadeonLeaf, kMaxFloat, -kMaxFloat);
    for (uint i = first; i < first + count; ++i)
    {
        const Entry entry = gEntries[i];
        result.bounds_min = min(result.bounds_min, entry.bounds_min);
        result.bounds_max = max(result.bounds_max, entry.bounds_max);
    }
    return result;
}

float center(Entry entry, uint axis)
{
    return 0.5 * entry.bounds_min[axis] + 0.5 * entry.bounds_max[axis];
}

uint partitionEntries(uint first, uint count)
{
    float3 center_min = kMaxFloat;
    float3 center_max = -kMaxFloat;
    for (uint i = first; i < first + count; ++i)
    {
        const Entry entry = gEntries[i];
        const float3 entry_center = 0.5 * entry.bounds_min + 0.5 * entry.bounds_max;
        center_min = min(center_min, entry_center);
        center_max = max(center_max, entry_center);
    }
    float best_cost = kMaxFloat;
    uint best_axis = 0;
    float best_position = 0.0;
    const uint min_side = max(1u, count / 4u);
    // Small upper-level frontier: evaluate binned SAH candidates directly.
    // Limit imbalance to keep the build and traversal stacks bounded.
    for (uint axis = 0; axis < 3; ++axis)
    {
        const float extent = center_max[axis] - center_min[axis];
        if (extent <= 0.0)
        {
            continue;
        }
        for (uint bin = 1; bin < kBins; ++bin)
        {
            const float position = center_min[axis] + extent * (float(bin) / kBins);
            float3 left_min = kMaxFloat;
            float3 left_max = -kMaxFloat;
            float3 right_min = kMaxFloat;
            float3 right_max = -kMaxFloat;
            uint left_count = 0;
            for (uint i = first; i < first + count; ++i)
            {
                const Entry entry = gEntries[i];
                if (center(entry, axis) < position)
                {
                    ++left_count;
                    left_min = min(left_min, entry.bounds_min);
                    left_max = max(left_max, entry.bounds_max);
                }
                else
                {
                    right_min = min(right_min, entry.bounds_min);
                    right_max = max(right_max, entry.bounds_max);
                }
            }
            if (left_count >= min_side && count - left_count >= min_side)
            {
                const float cost = left_count * area(left_min, left_max) + (count - left_count) * area(right_min, right_max);
                if (cost < best_cost)
                {
                    best_cost = cost;
                    best_axis = axis;
                    best_position = position;
                }
            }
        }
    }
    if (best_cost == kMaxFloat)
    {
        return count / 2;
    }
    uint split = first;
    for (uint i = first; i < first + count; ++i)
    {
        const Entry entry = gEntries[i];
        if (center(entry, best_axis) < best_position)
        {
            const Entry displaced = gEntries[split];
            gEntries[i] = displaced;
            gEntries[split++] = entry;
        }
    }
    return split - first;
}

#ifdef SHARED_DIRECT_ROOTS
uint entryReference(Entry entry)
{
#ifdef SHARED_WIDE_ROOTS
    return encodeSharedWideReference(entry.instance, entry.node, gSharedNodeBits);
#else
    return encodeSharedBlasReference(entry.instance, entry.node, gSharedNodeBits);
#endif
}
#else
void writeInstanceLeaf(uint destination, Entry entry)
{
    RadeonBvhNode leaf = (RadeonBvhNode)0;
    leaf.left_child = kRadeonLeaf;
    leaf.right_child = entry.instance;
    leaf.unused0 = entry.node;
    gNodes[destination] = leaf;
}
#endif

#ifdef SHARED_WIDE_REFIT
void refitChild(uint address, inout float3 bounds_min, inout float3 bounds_max)
{
    if ((address & kWideLeafBit) == 0)
    {
        const RadeonBvhNode child = gNodes[address];
        bounds_min = min(child.left_min_or_v0, child.right_min_or_v2);
        bounds_max = max(child.left_max_or_v1, child.right_max_or_v3);
        return;
    }

    // Only local instances move. World-space entries can represent a subset
    // of a BLAS, so keep their original subtree bounds and entry addresses.
    const uint instance = (address & ~kWideClusterTag) >> gSharedNodeBits;
    if (instance < gFirstWorldInstance)
    {
        const Entry entry = getRootEntry(instance);
        bounds_min = entry.bounds_min;
        bounds_max = entry.bounds_max;
    }
}

[numthreads(1, 1, 1)]
void computeShader()
{
    // The builder assigns both children after the parent. Reverse order
    // visits each internal node once without a parent table or a stack.
    uint remaining = gNodes[0].unused0;
    while (remaining != 0)
    {
        const uint index = --remaining;
        RadeonBvhNode node = gNodes[index];
        refitChild(node.left_child, node.left_min_or_v0, node.left_max_or_v1);
        if (node.right_child == kRadeonLeaf)
        {
            // Single-instance TLAS stores the same bounds in both slots.
            node.right_min_or_v2 = node.left_min_or_v0;
            node.right_max_or_v3 = node.left_max_or_v1;
        }
        else
        {
            refitChild(node.right_child, node.right_min_or_v2, node.right_max_or_v3);
        }
        gNodes[index] = node;
    }
}
#else
[numthreads(1, 1, 1)]
void computeShader()
{
    uint entry_count = 0;
    const uint instance_count = (gOriginalTopCount + 1) / 2;
    for (uint instance = 0; instance < instance_count; ++instance)
    {
        appendRoots(getRootEntry(instance), entry_count);
    }

    const uint root = 0;
    uint next_node = root + 1;
    if (entry_count == 0 || entry_count > gEntryCapacity)
    {
        // Rebuild from complete instance roots if the frontier cannot be represented.
        entry_count = instance_count;
        for (uint instance = 0; instance < instance_count; ++instance)
        {
            gEntries[instance] = getRootEntry(instance);
        }
    }
    if (entry_count == 1)
    {
        const Entry entry = gEntries[0];
#ifndef SHARED_DIRECT_ROOTS
        writeInstanceLeaf(root, entry);
#else
        RadeonBvhNode node = (RadeonBvhNode)0;
        node.left_child = entryReference(entry);
        node.right_child = kRadeonLeaf;
        node.left_min_or_v0 = node.right_min_or_v2 = entry.bounds_min;
        node.left_max_or_v1 = node.right_max_or_v3 = entry.bounds_max;
        gNodes[root] = node;
#endif
    }
    else
    {
        // Process one side immediately and retain the other on a bounded stack.
        // A split always contains at least 1/4 of the input on either side.
        Task pending[64];
        uint stack_size = 1;
        Task root_task = { 0, entry_count, root };
        pending[0] = root_task;
        while (stack_size != 0)
        {
            const Task task = pending[--stack_size];
            const uint split = partitionEntries(task.first, task.count);
            const uint right_count = task.count - split;
            const Entry left = rangeBounds(task.first, split);
            const Entry right = rangeBounds(task.first + split, right_count);
            RadeonBvhNode node = (RadeonBvhNode)0;
            if (split == 1)
            {
#ifdef SHARED_DIRECT_ROOTS
                node.left_child = entryReference(gEntries[task.first]);
#else
                node.left_child = next_node++;
                writeInstanceLeaf(node.left_child, gEntries[task.first]);
#endif
            }
            else
            {
                node.left_child = next_node++;
                Task left_task = { task.first, split, node.left_child };
                pending[stack_size++] = left_task;
            }
            if (right_count == 1)
            {
#ifdef SHARED_DIRECT_ROOTS
                node.right_child = entryReference(gEntries[task.first + split]);
#else
                node.right_child = next_node++;
                writeInstanceLeaf(node.right_child, gEntries[task.first + split]);
#endif
            }
            else
            {
                node.right_child = next_node++;
                Task right_task = { task.first + split, right_count, node.right_child };
                pending[stack_size++] = right_task;
            }
            node.left_min_or_v0 = left.bounds_min;
            node.left_max_or_v1 = left.bounds_max;
            node.right_min_or_v2 = right.bounds_min;
            node.right_max_or_v3 = right.bounds_max;
            gNodes[task.destination] = node;
        }
    }
    gCounts[0] = entry_count;
#ifndef SHARED_DIRECT_ROOTS
    gCounts[1] = next_node - root - entry_count;
#else
    // Persist the actual node count in the root for transform-only updates.
    gNodes[root].unused0 = next_node;
    gCounts[1] = next_node - root;
#endif
}
#endif
