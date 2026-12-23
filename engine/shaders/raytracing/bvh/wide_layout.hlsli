#ifndef BOREAL_WIDE_LAYOUT_HLSLI
#define BOREAL_WIDE_LAYOUT_HLSLI

#ifdef WIDE_SHARED_BUILD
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

#if defined(WIDE_SHARED_BUILD) && !defined(WIDE_EMIT)
void allocateContiguousChildren(uint index)
{
    if (index >= gInternalCount)
    {
        return;
    }

    uint leaves[WIDE_LEAF_CLUSTERS];
    bool planned = false;
    uint cluster_count = 0;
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
        else if (planned)
        {
            triangles = (gSahPlans[child_index].splits & 3u) == 0 ? 2 : 0;
        }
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
    if (planned)
    {
        const uint2 base = depthFirstGroupBase(index);
        node_base = base.x;
        triangle_base = base.y;
    }
#ifdef WIDE_BUILD_STATS
    const uint wave_links = WaveActiveSum(count);
    if (WaveIsFirstLane())
    {
        InterlockedAdd(gNextChild[2], wave_links);
    }
#endif
    if (index == 0)
    {
        if (planned)
        {
            writeWideAddress(0, encodeWideNode(0, count));
        }
        else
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

#endif // BOREAL_WIDE_LAYOUT_HLSLI
