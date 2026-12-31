// Include everything together to catch collisions in HLSL's global namespace.
#ifndef __cplusplus
#define POINT_SHADOW_MAP_COUNT 96
#define POINT_SHADOW_SLOT_VECTORS 64
#endif

#include "shared/culling.hlsli"
#include "shared/debug_views.hlsli"
#include "shared/diffuse.hlsli"
#include "shared/geometry.hlsli"
#include "shared/gi_lighting.hlsli"
#include "shared/lighting.hlsli"
#include "shared/material.hlsli"
#include "shared/mesh_decals.hlsli"
#include "shared/pixel_gi.hlsli"
#include "shared/point_light.hlsli"
#include "shared/postprocess.hlsli"
#include "shared/ray_traversal.hlsli"
#include "shared/shadows.hlsli"
#include "shared/types.hlsli"

#ifdef __cplusplus
using namespace render;

static_assert(kRayDispatchWord == 1 && kRayIndexHeaderWords == 4);
static_assert(sizeof(DiffuseSkyRayConstants) == 104);
static_assert(sizeof(SkyFilterConstants) == 12);
static_assert(offsetof(SkyFilterConstants, filtered) == 8);
static_assert(offsetof(SkyBatch, sky_intensity) == 12);
static_assert(offsetof(DiffuseSkyRayConstants, batch) == 80);
static_assert(offsetof(SkyBatch, first_sample) == 16);
static_assert(sizeof(pixelgi::PixelLightingConstants) == 152);
static_assert(sizeof(pixelgi::BounceRayConstants) == 32);
static_assert(offsetof(pixelgi::BounceRayConstants, hit_cache_mask) == 16);
static_assert(offsetof(pixelgi::BounceRayConstants, share_paths) == 24);
static_assert(sizeof(ToneMappingConstants) == 24);
static_assert(offsetof(ToneMappingConstants, debug_view) == 4);
static_assert(offsetof(ToneMappingConstants, taa_debug_view) == 8);
static_assert(sizeof(EPassPreviewMode) == sizeof(uint32_t));
static_assert(sizeof(pixelgi::SkyBounceRayConstants) == 48);
static_assert(sizeof(ScatterTransform) == 92);
static_assert(offsetof(ScatterTransform, world) == 4);
static_assert(offsetof(ScatterTransform, local_bounds) == 68);
static_assert(offsetof(TerrainCoverConstants, uv_scale) == 56);
static_assert(sizeof(TerrainCoverConstants) == 60);
static_assert(offsetof(MeshDecalConstants, eye) == 64);
static_assert(offsetof(MeshDecalGridConstants, large_count) == 4);
static_assert(offsetof(MeshDecalTriangle, uv) == 60);
static_assert(offsetof(MeshDecalTriangle, color_a) == 84);
static_assert(offsetof(pixelgi::FrameConstants, camera_x) == 216);
static_assert(offsetof(pixelgi::FrameConstants, camera_z) == 224);

int main()
{
	using namespace pixelgi;

	// Include zero (private GGX), the largest one-based 10+10 bit code and every owner probe.
	for (uint32_t probe = 0; probe <= 4; ++probe)
	{
		for (uint32_t code = 0; code <= (1u << 20u); ++code)
		{
			const uint32_t record = packBrdfSample(code, probe);
			if (brdfSampleSource(record, 42) != 42 || (record & kBrdfSampleMask) != code || (record >> kBrdfSampleBits) != probe)
			{
				return 2;
			}
			// Publication to specular stores just the sample and two visibility bits in an FP32 channel.
			for (uint32_t visibility = 0; visibility < 4; ++visibility)
			{
				const float cached = static_cast<float>(1u + visibility + ((record & kBrdfSampleMask) << 2u));
				const uint32_t unpacked = static_cast<uint32_t>(cached) - 1u;
				if ((unpacked >> 2u) != code || (unpacked & 3u) != visibility) return 3;
			}
		}
	}
	if (brdfSampleSource(kBrdfFollowerBit, 1) != 0 || brdfSampleSource(0xffffffffu, 0) != kBrdfFollowerBit - 1u) return 4;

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
ConstantBuffer<ToneMappingConstants> gPost : register(b3);
ConstantBuffer<SkyFilterConstants> gFilter : register(b4);
StructuredBuffer<ScatterTransform> gUpdates : register(t0);
ConstantBuffer<MeshDecalConstants> gDecal : register(b5);
ConstantBuffer<MeshDecalGridConstants> gGrid : register(b6);
StructuredBuffer<MeshDecalTriangle> gTriangles : register(t1);
RWBuffer<float> gOutput : register(u0);

[numthreads(1, 1, 1)]
void computeShader()
{
    const float distance = gPost.debug_view == EDebugRenderView::kDepth ? gPost.far_plane : gPrimary.trace_distance;
    gOutput[0] = distance + gBounce.trace_distance + gCover.uv_scale + gUpdates[0].world[0][0];
    gOutput[1] = gFilter.filtered != 0 ? gFilter.far_plane : gFilter.near_plane;
    gOutput[2] = gTriangles[gGrid.cell_mask].color_a.a + gDecal.eye.x + gGrid.large_count;
}
#endif
