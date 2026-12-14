#include "csm_receiver_tiles.hlsli"
#include "directional_shadow_sampling.hlsli"

Texture2D<float> gSceneDepth : register(t0);
Texture2D<float4> gWorldNormal : register(t1);
RWBuffer<uint> gReceiverRows : register(u0);

cbuffer ShadowResolve : register(b0)
{
    float4x4 gInverseViewProjection;
    DirectionalShadowSamplingConstants gDirectionalShadow;
}

groupshared uint4 gClusterBounds[kCascadeCount];

[numthreads(CSM_RECEIVER_GROUP_SIZE, CSM_RECEIVER_GROUP_SIZE, 1)]
void computeShader(uint3 thread_id : SV_DispatchThreadID, uint group_index : SV_GroupIndex)
{
    if (group_index < kCascadeCount)
    {
        gClusterBounds[group_index] = uint4(kReceiverTiles, kReceiverTiles, 0, 0);
    }
    GroupMemoryBarrierWithGroupSync();

    uint width, height;
    gSceneDepth.GetDimensions(width, height);
    uint cascade = kCascadeCount;
    uint blend_cascade = kCascadeCount;
    float3 receiver = 0.0;
    if (all(thread_id.xy < uint2(width, height)))
    {
        const int3 pixel = int3(thread_id.xy, 0);
        const float depth = gSceneDepth.Load(pixel);
        const float view_depth = linearizeDepth(depth, gDirectionalShadow.camera_near, gDirectionalShadow.camera_far);
        if (depth < 1.0 && view_depth < gDirectionalShadow.split_depths_and_blend.z)
        {
            cascade = selectDirectionalShadowCascade(gDirectionalShadow, view_depth);
            if (view_depth > getDirectionalShadowBlendStart(gDirectionalShadow, cascade))
            {
                blend_cascade = cascade + 1;
            }
            const float3 world = reconstructWorldPosition(getPixelCenter(pixel.xy), depth, float2(width, height), gInverseViewProjection);
            receiver = world + gWorldNormal.Load(pixel).xyz * gDirectionalShadow.depth_biases_and_normal_bias.w;
        }
    }

    const float padding = getDirectionalShadowFilterFootprint(gDirectionalShadow) / CSM_CASCADE_SIZE;
    [unroll]
    for (uint i = 0; i < kCascadeCount; ++i)
    {
        uint2 first = kReceiverTiles;
        uint2 last = 0;
        if (i == cascade || i == blend_cascade)
        {
            const float3 ndc = projectDirectionalShadowReceiver(gDirectionalShadow, receiver, i);
            const float2 uv = ndcToUv(ndc.xy);
            first = getReceiverTile(uv - padding);
            last = getReceiverTile(uv + padding);
        }

        const uint2 wave_first = WaveActiveMin(first);
        const uint2 wave_last = WaveActiveMax(last);
        if (WaveIsFirstLane() && wave_first.x < kReceiverTiles)
        {
            InterlockedMin(gClusterBounds[i].x, wave_first.x);
            InterlockedMin(gClusterBounds[i].y, wave_first.y);
            InterlockedMax(gClusterBounds[i].z, wave_last.x);
            InterlockedMax(gClusterBounds[i].w, wave_last.y);
        }
    }
    GroupMemoryBarrierWithGroupSync();

    if (group_index < kCascadeCount)
    {
        const uint4 bounds = gClusterBounds[group_index];
        if (bounds.x < kReceiverTiles)
        {
            // A rectangle may cover extra cells at depth discontinuities, keeping the test conservative.
            markReceiverTiles(gReceiverRows, group_index, bounds.xy, bounds.zw);
        }
    }
}
