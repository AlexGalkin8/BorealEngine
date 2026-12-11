#include "bitonic_sort.hlsli"
#include "mesh_instance.hlsli"

struct IndexedGeometryDraw
{
    uint4 vertex_buffer;
    uint4 index_buffer;
    uint draw_index;
    uint index_count;
    uint instance_count;
    uint first_index;
    int base_vertex;
    uint first_instance;
};

StructuredBuffer<MeshInstance> gMeshInstances : register(t0);
StructuredBuffer<uint> gVisibleInstances : register(t1);
StructuredBuffer<IndexedGeometryDraw> gDrawTemplates : register(t2);
RWStructuredBuffer<IndexedGeometryDraw> gDraws : register(u0);

cbuffer TranslucentSortConstants : register(b0)
{
    float3 gViewForward;
    uint gOpaqueCount;
    uint gTranslucentCount;
}

uint getBackToFrontKey(float depth)
{
    const uint bits = asuint(depth == 0.0 ? 0.0 : depth);
    const uint ascending = (bits & 0x80000000u) ? ~bits : (bits ^ 0x80000000u);
    return isnan(depth) ? kInvalidSortEntry - 1 : ~ascending;
}

[numthreads(kSortThreadCount, 1, 1)]
void computeShader(uint lane : SV_GroupIndex)
{
    const uint visible_count = gVisibleInstances[gOpaqueCount + gTranslucentCount];
    const uint padded_count = getBitonicPaddedCount(visible_count);
    for (uint index = lane; index < padded_count; index += kSortThreadCount)
    {
        uint2 entry = kInvalidSortEntry;
        if (index < visible_count)
        {
            const uint instance_index = gVisibleInstances[gOpaqueCount + index];
            const float depth = dot(gMeshInstances[instance_index].bounds_center, gViewForward);
            entry = uint2(getBackToFrontKey(depth), instance_index - gOpaqueCount);
        }
        gSortEntries[index] = entry;
    }
    sortBitonicEntries(lane, padded_count);

    if (lane == 0)
    {
        IndexedGeometryDraw header = (IndexedGeometryDraw)0;
        header.vertex_buffer.x = visible_count;
        gDraws[0] = header;
    }
    for (uint index = lane; index < visible_count; index += kSortThreadCount)
    {
        gDraws[index + 1] = gDrawTemplates[gSortEntries[index].y];
    }
}
