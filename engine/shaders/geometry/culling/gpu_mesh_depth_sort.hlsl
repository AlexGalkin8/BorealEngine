#include "geometry/culling/gpu_mesh_culling.hlsli"
#include "geometry/mesh_instance.hlsli"

struct DepthEntry
{
    float depth;
    uint instance_index;
};

StructuredBuffer<MeshInstance> gMeshInstances : register(t0);
StructuredBuffer<BatchWork> gBatchWork : register(t1);
StructuredBuffer<uint> gVisibleInstances : register(t2);
Buffer<uint> gIndirectArguments : register(t3);
RWStructuredBuffer<DepthEntry> gScratch : register(u0);
RWStructuredBuffer<uint> gDepthInstances : register(u1);

cbuffer DepthSortConstants : register(b0)
{
    float3 gViewForward;
    uint gMergeWidth;
    uint gSourceOffset;
    uint gDestinationOffset;
    uint gWorkOffset;
}

static const uint kInstanceCountWord = 1;
static const uint kInvalidInstance = 0xFFFFFFFFu;
static const uint kPositiveInfinityBits = 0x7F800000u;

groupshared DepthEntry gTile[kGroupSize];

bool comesBefore(DepthEntry a, DepthEntry b)
{
    return a.depth < b.depth || (a.depth == b.depth && a.instance_index < b.instance_index);
}

void sortTile(uint lane, uint tile_start, uint tile_count, bool final_tile)
{
    if (tile_count == 1 && final_tile)
    {
        if (lane == 0)
        {
            gDepthInstances[tile_start] = gVisibleInstances[tile_start];
        }
        return;
    }

    DepthEntry entry = { asfloat(kPositiveInfinityBits), kInvalidInstance };
    if (lane < tile_count)
    {
        entry.instance_index = gVisibleInstances[tile_start + lane];
        // Camera translation adds the same constant to every view-space depth.
        const float depth = dot(gMeshInstances[entry.instance_index].bounds_center, gViewForward);
        entry.depth = isnan(depth) ? asfloat(kPositiveInfinityBits) : depth;
    }
    gTile[lane] = entry;
    GroupMemoryBarrierWithGroupSync();

    // Pad the partial tile to a power of two and sort it with a bitonic network.
    for (uint size = 2; size < 2 * tile_count; size <<= 1)
    {
        for (uint stride = size >> 1; stride > 0; stride >>= 1)
        {
            const uint other = lane ^ stride;
            if (other > lane)
            {
                const DepthEntry a = gTile[lane];
                const DepthEntry b = gTile[other];
                const bool ascending = (lane & size) == 0;
                if (ascending ? comesBefore(b, a) : comesBefore(a, b))
                {
                    gTile[lane] = b;
                    gTile[other] = a;
                }
            }
            GroupMemoryBarrierWithGroupSync();
        }
    }

    if (lane < tile_count)
    {
        const DepthEntry sorted = gTile[lane];
        if (final_tile)
        {
            gDepthInstances[tile_start + lane] = sorted.instance_index;
        }
        else
        {
            gScratch[tile_start + lane] = sorted;
        }
    }
}

void mergeRuns(uint batch_start, uint visible_count, uint index)
{
    const uint run_size = 2 * gMergeWidth;
    const uint first = index & ~(run_size - 1);
    const uint middle = min(first + gMergeWidth, visible_count);
    const uint end = min(first + run_size, visible_count);
    const bool left = index < middle;
    const uint other_first = left ? middle : first;
    const uint source = gSourceOffset + batch_start;
    const DepthEntry entry = gScratch[source + index];

    // Rank in the merged run is the sum of ranks in both inputs. Instance ID breaks depth ties.
    uint lower = other_first;
    uint upper = left ? end : middle;
    while (lower < upper)
    {
        const uint probe = lower + (upper - lower) / 2;
        if (comesBefore(gScratch[source + probe], entry))
        {
            lower = probe + 1;
        }
        else
        {
            upper = probe;
        }
    }

    const uint destination = batch_start + first + (index - (left ? first : middle)) + (lower - other_first);
    if (visible_count <= run_size)
    {
        gDepthInstances[destination] = entry.instance_index;
    }
    else
    {
        gScratch[gDestinationOffset + destination] = entry;
    }
}

[numthreads(kGroupSize, 1, 1)]
void computeShader(uint3 group_id : SV_GroupID, uint lane : SV_GroupIndex)
{
    const BatchWork work = gBatchWork[gWorkOffset + group_id.x];
    const uint visible_count = gIndirectArguments[work.batch_index * kArgumentWords + kInstanceCountWord];
    const uint tile_index = work.first_instance - work.batch_instance_offset;
    if (tile_index >= visible_count)
    {
        return;
    }

    if (gMergeWidth == 0)
    {
        sortTile(lane, work.first_instance, min(kGroupSize, visible_count - tile_index), visible_count <= kGroupSize);
    }
    else if (visible_count > gMergeWidth && tile_index + lane < visible_count)
    {
        mergeRuns(work.batch_instance_offset, visible_count, tile_index + lane);
    }
}
