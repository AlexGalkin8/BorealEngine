// Include everything together to catch collisions in HLSL's global namespace.
#ifndef __cplusplus
#define POINT_SHADOW_MAP_COUNT 96
#define POINT_SHADOW_SLOT_VECTORS 64
#endif

#include "shared/culling.hlsli"
#include "shared/diffuse.hlsli"
#include "shared/geometry.hlsli"
#include "shared/gi_lighting.hlsli"
#include "shared/lighting.hlsli"
#include "shared/material.hlsli"
#include "shared/pixel_gi.hlsli"
#include "shared/point_light.hlsli"
#include "shared/postprocess.hlsli"
#include "shared/shadows.hlsli"
#include "shared/types.hlsli"

#ifdef __cplusplus
using namespace render;

static_assert(sizeof(DiffuseSkyRayConstants) == 88);
static_assert(sizeof(pixelgi::SkyBounceRayConstants) == 48);
static_assert(sizeof(ScatterTransform) == 92);
static_assert(offsetof(ScatterTransform, world) == 4);
static_assert(offsetof(ScatterTransform, local_bounds) == 68);
static_assert(offsetof(TerrainCoverConstants, uv_scale) == 56);
static_assert(sizeof(TerrainCoverConstants) == 60);
static_assert(offsetof(pixelgi::FrameConstants, camera_x) == 216);
static_assert(offsetof(pixelgi::FrameConstants, camera_z) == 224);

int main()
{
	for (uint32_t index = 0; index < scene::kMaxPointLights; ++index)
	{
		for (uint32_t slot = 0; slot <= scene::kMaxPointShadowMaps; ++slot)
		{
			// Set every adjacent byte to catch a missing mask after the right shift.
			const uint32_t shift = pointShadowSlotShift(index);
			const uint32_t packed = ~(kPointShadowSlotMask << shift) | (slot << shift);
			if (unpackPointShadowSlot(packed, index) != slot)
			{
				return 1;
			}
		}
	}
	return 0;
}
#else
ConstantBuffer<DiffuseSkyRayConstants> gPrimary : register(b0);
ConstantBuffer<SkyBounceRayConstants> gBounce : register(b1);
ConstantBuffer<TerrainCoverConstants> gCover : register(b2);
StructuredBuffer<ScatterTransform> gUpdates : register(t0);
RWBuffer<float> gOutput : register(u0);

[numthreads(1, 1, 1)]
void computeShader()
{
    gOutput[0] = gPrimary.trace_distance + gBounce.trace_distance + gCover.uv_scale + gUpdates[0].world[0][0];
}
#endif
