#include "shared/shadows.hlsli"
#include "lighting/shadows/csm_receiver_tiles.hlsli"
#include "lighting/shadows/directional_shadow_sampling.hlsli"
#include "shared/culling.hlsli"

StructuredBuffer<MeshInstance> gInstances : register(t0);
RWBuffer<uint> gReceiverRows : register(u0);

ConstantBuffer<TranslucentReceiverConstants> gReceivers : register(b0);

[numthreads(CSM_CULL_GROUP_SIZE, 1, 1)]
void computeShader(uint3 thread_id : SV_DispatchThreadID)
{
    if (thread_id.x >= gReceivers.instance_count)
    {
        return;
    }
    const MeshInstance instance = gInstances[gReceivers.instance_begin + thread_id.x];
    const float4 center = float4(instance.bounds.center, 1.0);
    const float3 half_extents = instance.bounds.half_extents;
    const float view_depth = dot(gReceivers.view_depth_row, center);
    const float depth_extent = dot(abs(gReceivers.view_depth_row.xyz), half_extents) + max(0.001, abs(view_depth) * 0.0001);
    const uint cascade = thread_id.y;
    const float near_depth = cascade == 0 ? gReceivers.sampling.camera_near : getDirectionalShadowBlendStart(gReceivers.sampling, cascade - 1);
    if (view_depth + depth_extent < near_depth || view_depth - depth_extent > gReceivers.sampling.split_depths_and_blend[cascade])
    {
        return;
    }

    // Grow the light-space AABB for the normal bias and the largest possible filter footprint.
    const float3 biased_half_extents = half_extents + abs(gReceivers.sampling.depth_biases_and_normal_bias.w);
    const uint projection_row = cascade * 3;
    const float4 light_x = gReceivers.sampling.light_projection_rows[projection_row];
    const float4 light_y = gReceivers.sampling.light_projection_rows[projection_row + 1];
    const float2 uv = ndcToUv(float2(dot(light_x, center), dot(light_y, center)));
    const float padding = getDirectionalShadowFilterFootprint(gReceivers.sampling) / CSM_CASCADE_SIZE;
    const float2 extent = 0.5 * float2(dot(abs(light_x.xyz), biased_half_extents), dot(abs(light_y.xyz), biased_half_extents)) + padding;
    if (any(uv + extent < 0.0) || any(uv - extent > 1.0))
    {
        return;
    }
    const uint2 first = getReceiverTile(uv - extent);
    const uint2 last = getReceiverTile(uv + extent);
    markReceiverTiles(gReceiverRows, cascade, first, last);
}
