#include "lighting/direct/point_light_data.hlsli"

StructuredBuffer<PointLight> gPointLights : register(t0);
Buffer<uint> gPointLightIndices : register(t1);
RWBuffer<uint> gPointLightTileMasks : register(u0);

cbuffer PointLightCullingConstants : register(b0)
{
    float4x4 gView;
    float3 gCameraPosition;
    float gNearPlane;
    float4 gProjectionScaleOffset;
    uint2 gDimensions;
    uint2 gTileDimensions;
    uint gLightCount;
    float gFarPlane;
}

static const uint kGroupSize = 64;
groupshared uint4 gTileBounds;
groupshared bool gLightCoversTiles;

float2 projectBounds(float center, float radius, float near_z, float far_z, float scale, float offset)
{
    const float low = center - radius;
    const float high = center + radius;
    return float2(min(low / near_z, low / far_z), max(high / near_z, high / far_z)) * scale + offset;
}

bool getLightTileBounds(PointLight light, out uint4 bounds)
{
    bounds = 0;
    const float3 center = mul(gView, float4(light.position - gCameraPosition, 0.0)).xyz;
    const float far_z = center.z + light.radius;
    const float near_z = max(gNearPlane, center.z - light.radius);
    if (far_z < near_z || near_z > gFarPlane)
    {
        return false;
    }

    // Project a conservative box clipped to the near plane with the G-buffer's jitter.
    const float2 x = projectBounds(center.x, light.radius, near_z, far_z, gProjectionScaleOffset.x, gProjectionScaleOffset.z);
    const float2 y = projectBounds(center.y, light.radius, near_z, far_z, gProjectionScaleOffset.y, gProjectionScaleOffset.w);
    if (x.y < -1.0 || x.x > 1.0 || y.y < -1.0 || y.x > 1.0)
    {
        return false;
    }

    const float2 top_left = float2(0.5 + 0.5 * x.x, 0.5 - 0.5 * y.y);
    const float2 bottom_right = float2(0.5 + 0.5 * x.y, 0.5 - 0.5 * y.x);
    bounds.xy = min(uint2(clamp(top_left * gDimensions - 1.0, 0.0, float2(gDimensions))) / kPointLightTileSize, gTileDimensions - 1);
    bounds.zw = min(uint2(clamp(bottom_right * gDimensions + 1.0, 0.0, float2(gDimensions))) / kPointLightTileSize, gTileDimensions - 1);
    return true;
}

[numthreads(kGroupSize, 1, 1)]
void computeShader(uint3 group_id : SV_GroupID, uint group_index : SV_GroupIndex)
{
    const uint light_index = group_id.x;
    const uint words = (gLightCount + kPointLightMaskBits - 1) / kPointLightMaskBits;
    if (group_index == 0)
    {
        uint4 bounds;
        const bool covers_tiles = getLightTileBounds(gPointLights[gPointLightIndices[light_index]], bounds);
        gLightCoversTiles = covers_tiles;
        gTileBounds = bounds;
#ifdef BOREAL_POINT_LIGHT_CULLING_STATS
        // The counter follows the active mask words. Only the first lane counts each light.
        if (covers_tiles)
        {
            InterlockedAdd(gPointLightTileMasks[gTileDimensions.x * gTileDimensions.y * words], 1u);
        }
#endif
    }
    GroupMemoryBarrierWithGroupSync();
    if (!gLightCoversTiles)
    {
        return;
    }

    const uint2 extent = gTileBounds.zw - gTileBounds.xy + 1;
    const uint word = light_index / kPointLightMaskBits;
    const uint bit = 1u << (light_index % kPointLightMaskBits);
    for (uint i = group_index; i < extent.x * extent.y; i += kGroupSize)
    {
        const uint2 tile = gTileBounds.xy + uint2(i % extent.x, i / extent.x);
        InterlockedOr(gPointLightTileMasks[(tile.y * gTileDimensions.x + tile.x) * words + word], bit);
    }
}
