#include "geometry/culling/frustum_culling.hlsli"
#include "geometry/culling/gpu_mesh_culling.hlsli"
#include "geometry/mesh_instance.hlsli"

struct BatchLod
{
    uint first_index;
    uint index_count;
    float error;
    uint first_visible_instance;
};

StructuredBuffer<MeshInstance> gMeshInstances : register(t0);
StructuredBuffer<BatchWork> gBatchWork : register(t1);
StructuredBuffer<BatchLod> gBatchLods : register(t2);
Texture2D<float> gOcclusionDepth : register(t3);
RWStructuredBuffer<uint> gVisibleInstances : register(u0);
RWBuffer<uint> gIndirectArguments : register(u1);

cbuffer CullingConstants : register(b0)
{
    float4 gFrustumPlanes[6];
    float4x4 gViewProjection;
    uint gOpaqueGroupCount;
    uint gOpaqueCount;
    uint gBatchCount;
    uint gTranslucentCount;
    float4 gViewDepthRow;
    float gLodProjectionScale;
    float gLodNearPlane;
    uint gOcclusionWidth;
    uint gOcclusionHeight;
    uint gOcclusionMips;
}

groupshared uint gVisibilityPrefix[kGroupSize];

bool isOccluded(CullingAABB bounds)
{
    if (gOcclusionMips == 0)
    {
        return false;
    }
    float2 minimum_uv = 1.0;
    float2 maximum_uv = 0.0;
    float nearest_depth = 1.0;
    // Project the entire world AABB. Near plane cuts and partial viewport coverage remain visible.
    [unroll]
    for (uint corner = 0; corner < 8; ++corner)
    {
        const float3 signs = float3((corner & 1u) ? 1.0 : -1.0, (corner & 2u) ? 1.0 : -1.0, (corner & 4u) ? 1.0 : -1.0);
        const float4 clip = mul(gViewProjection, float4(bounds.center + bounds.half_extents * signs, 1.0));
        if (clip.w <= 0.0 || clip.z <= 0.0 || clip.z >= clip.w)
        {
            return false;
        }
        const float3 ndc = clip.xyz / clip.w;
        const float2 uv = ndc.xy * float2(0.5, -0.5) + 0.5;
        if (any(uv < 0.0) || any(uv > 1.0))
        {
            return false;
        }
        minimum_uv = min(minimum_uv, uv);
        maximum_uv = max(maximum_uv, uv);
        nearest_depth = min(nearest_depth, ndc.z);
    }
    const uint2 full_size = uint2(gOcclusionWidth, gOcclusionHeight);
    // Include raster coverage uncertainty at the rectangle edges.
    minimum_uv = max(0.0, minimum_uv - rcp(float2(full_size)));
    maximum_uv = min(1.0, maximum_uv + rcp(float2(full_size)));
    const float2 extent = (maximum_uv - minimum_uv) * full_size;
    const uint mip = min(gOcclusionMips - 1, uint(max(0.0, ceil(log2(max(1.0, max(extent.x, extent.y)))))));
    const uint2 size = max(full_size >> mip, 1u);
    const uint2 first = min(uint2(minimum_uv * size), size - 1);
    const uint2 last = min(uint2(maximum_uv * size), size - 1);
    float farthest_depth = 0.0;
    for (uint y = first.y; y <= last.y; ++y)
    {
        for (uint x = first.x; x <= last.x; ++x)
        {
            farthest_depth = max(farthest_depth, gOcclusionDepth.Load(int3(uint2(x, y), mip)));
        }
    }
    return nearest_depth > farthest_depth + 1e-5;
}

bool isInstanceVisible(uint instance_index)
{
    const MeshInstance instance = gMeshInstances[instance_index];
    const CullingAABB bounds = { instance.bounds_center, instance.bounds_half_extents };
    return isVisible(bounds, gFrustumPlanes);
}

uint chooseCameraLod(MeshInstance instance, const BatchWork work)
{
    // Project the error using the nearest depth of the instance's world-space bounds.
    const float near_depth = dot(gViewDepthRow.xyz, instance.bounds_center) + gViewDepthRow.w -
        dot(abs(gViewDepthRow.xyz), instance.bounds_half_extents);
    if (near_depth <= gLodNearPlane)
    {
        return 0;
    }
    const float3x3 axes = transpose((float3x3)instance.world);
    const float xy = abs(dot(axes[0], axes[1]));
    const float xz = abs(dot(axes[0], axes[2]));
    const float yz = abs(dot(axes[1], axes[2]));
    // Bound the scale for nonuniform scaling and shear, as in the CPU draw path.
    const float3 row_sums = float3(dot(axes[0], axes[0]) + xy + xz, dot(axes[1], axes[1]) + xy + yz, dot(axes[2], axes[2]) + xz + yz);
    const float scale = sqrt(max(row_sums.x, max(row_sums.y, row_sums.z))) * gLodProjectionScale;
    for (uint lod = work.lod_count - 1; lod > 0; --lod)
    {
        if (gBatchLods[work.batch_index + lod].error * scale <= near_depth)
        {
            return lod;
        }
    }
    return 0;
}

void compactTranslucency(uint lane)
{
    // A single group compacts the translucent draws before depth sorting.
    uint visible_offset = 0;
    for (uint first = 0; first < gTranslucentCount; first += kGroupSize)
    {
        const uint draw_index = first + lane;
        const uint instance_index = gOpaqueCount + draw_index;
        const bool visible = draw_index < gTranslucentCount && isInstanceVisible(instance_index);
        gVisibilityPrefix[lane] = visible ? 1 : 0;
        GroupMemoryBarrierWithGroupSync();

        for (uint stride = 1; stride < kGroupSize; stride *= 2)
        {
            const uint preceding = lane >= stride ? gVisibilityPrefix[lane - stride] : 0;
            GroupMemoryBarrierWithGroupSync();
            gVisibilityPrefix[lane] += preceding;
            GroupMemoryBarrierWithGroupSync();
        }

        if (visible)
        {
            const uint compact_index = gOpaqueCount + visible_offset + gVisibilityPrefix[lane] - 1;
            gVisibleInstances[compact_index] = instance_index;
        }
        visible_offset += gVisibilityPrefix[kGroupSize - 1];
        GroupMemoryBarrierWithGroupSync();
    }
    if (lane == 0)
    {
        gVisibleInstances[gOpaqueCount + gTranslucentCount] = visible_offset;
        gIndirectArguments[gBatchCount * kArgumentWords + 1] = visible_offset;
    }
}

[numthreads(kGroupSize, 1, 1)]
void computeShader(uint3 group_id : SV_GroupID, uint group_index : SV_GroupIndex)
{
    if (group_id.x == gOpaqueGroupCount)
    {
        compactTranslucency(group_index);
        return;
    }

    const BatchWork work = gBatchWork[group_id.x];
    // The first group initializes the index range for each LOD. The clear initializes the other argument words.
    if (group_index < work.lod_count && work.first_instance == work.batch_instance_offset)
    {
        const uint batch_index = work.batch_index + group_index;
        const BatchLod lod = gBatchLods[batch_index];
        gIndirectArguments[batch_index * kArgumentWords] = lod.index_count;
        gIndirectArguments[batch_index * kArgumentWords + 2] = lod.first_index;
    }

    const uint instance_index = work.first_instance + group_index;
    bool visible = false;
    uint selected_lod = 0;
    if (group_index < work.instance_count)
    {
        const MeshInstance instance = gMeshInstances[instance_index];
        const CullingAABB bounds = { instance.bounds_center, instance.bounds_half_extents };
        visible = isVisible(bounds, gFrustumPlanes) && !isOccluded(bounds);
        if (visible && work.lod_count > 1)
        {
            selected_lod = chooseCameraLod(instance, work);
        }
    }
    for (uint lod = 0; lod < work.lod_count; ++lod)
    {
        const bool selected = visible && selected_lod == lod;
        const uint count = WaveActiveCountBits(selected);
        if (count != 0)
        {
            const uint batch_index = work.batch_index + lod;
            const uint local_index = WavePrefixCountBits(selected);
            uint offset = 0;
            if (WaveIsFirstLane())
            {
                InterlockedAdd(gIndirectArguments[batch_index * kArgumentWords + 1], count, offset);
            }
            offset = WaveReadLaneFirst(offset);
            if (selected)
            {
                const uint first = gBatchLods[batch_index].first_visible_instance;
                gVisibleInstances[first + offset + local_index] = instance_index;
            }
        }
    }
}
