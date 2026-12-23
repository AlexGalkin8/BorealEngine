#include "shared/shadows.hlsli"
#include "lighting/shadows/csm_receiver_tiles.hlsli"
#include "geometry/culling/frustum_culling.hlsli"
#include "geometry/indexed_geometry_draw.hlsli"

struct ShadowCasterLod
{
    uint first_index;
    uint index_count;
    float error;
};

struct ShadowCullCandidate
{
    CullingAABB bounds;
    uint command_index;
    uint range_begin;
    ShadowCasterLod lods[2];
};

StructuredBuffer<IndexedGeometryDraw> gTemplates : register(t0);
StructuredBuffer<ShadowCullCandidate> gCandidates : register(t1);
ByteAddressBuffer gCascadeData : register(t2);
Buffer<uint> gReceiverRows : register(t3);
RWStructuredBuffer<IndexedGeometryDraw> gCascadeDraws : register(u0);

ConstantBuffer<CascadeCullConstants> gCascadeCull : register(b0);

static const uint kRangeCount = 8;
static const uint kFrustumBytes = 6 * 16;

bool overlapsShadowReceivers(CullingAABB bounds, float4 left_plane, float4 bottom_plane, uint cascade)
{
    // Orthographic W is 1. The left and bottom planes are projection rows X/Y plus W.
    const float4 center = float4(bounds.center, 1.0);
    const float2 uv_center = float2(0.5 * dot(left_plane, center), 1.0 - 0.5 * dot(bottom_plane, center));
    const float2 uv_extent = 0.5 * float2(dot(abs(left_plane.xyz), bounds.half_extents), dot(abs(bottom_plane.xyz), bounds.half_extents));
    const uint2 first = getReceiverTile(uv_center - uv_extent - 1e-5);
    const uint2 last = getReceiverTile(uv_center + uv_extent + 1e-5);
    const uint columns = makeReceiverColumnMask(first.x, last.x);
    for (uint row = first.y; row <= last.y; ++row)
    {
        if ((gReceiverRows[getReceiverRowIndex(cascade, row)] & columns) != 0)
        {
            return true;
        }
    }
    return false;
}

[numthreads(64, 1, 1)]
void computeShader(uint3 thread_id : SV_DispatchThreadID)
{
    if (gCascadeCull.reset_counts != 0)
    {
        if (thread_id.x < kCascadeCount * kRangeCount)
        {
            const uint range = thread_id.x % kRangeCount;
            const uint cascade = thread_id.x / kRangeCount;
            const uint header = gCascadeData.Load(gCascadeCull.upload_offset + kCascadeCount * kFrustumBytes + range * 4);
            if (header != 0xffffffffu)
            {
                gCascadeDraws[cascade * gCascadeCull.argument_count + header].vertex_buffer.x = 0;
            }
        }
        return;
    }

    if (thread_id.x >= gCascadeCull.candidate_count)
    {
        return;
    }

    float4 frustum_planes[6];
    const uint plane_offset = gCascadeCull.upload_offset + thread_id.y * kFrustumBytes;
    [unroll]
    for (uint plane = 0; plane < 6; ++plane)
    {
        frustum_planes[plane] = asfloat(gCascadeData.Load4(plane_offset + plane * 16));
    }

    const ShadowCullCandidate candidate = gCandidates[thread_id.x];
    if (!isVisible(candidate.bounds, frustum_planes) || (gCascadeCull.use_receiver_mask != 0 &&
        !overlapsShadowReceivers(candidate.bounds, frustum_planes[0], frustum_planes[2], thread_id.y)))
    {
        return;
    }

    IndexedGeometryDraw draw = gTemplates[candidate.command_index];
    if (thread_id.y == kCascadeCount - 1)
    {
        // Ranges share the LOD0 vertex buffer. Keep the coarsest range within one shadow texel.
        [unroll]
        for (uint level = 0; level < 2; ++level)
        {
            const ShadowCasterLod lod = candidate.lods[level];
            if (lod.index_count != 0 && lod.error <= gCascadeCull.far_lod_error)
            {
                draw.first_index = lod.first_index;
                draw.index_count = lod.index_count;
            }
        }
    }

    // The first word of each range is the GPU count consumed by ExecuteIndirect.
    const uint header = thread_id.y * gCascadeCull.argument_count + candidate.range_begin;
    uint visible_index;
    InterlockedAdd(gCascadeDraws[header].vertex_buffer.x, 1, visible_index);
    gCascadeDraws[header + 1 + visible_index] = draw;
}
