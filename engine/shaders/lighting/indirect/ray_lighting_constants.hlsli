#ifndef BOREAL_RAY_LIGHTING_CONSTANTS_HLSLI
#define BOREAL_RAY_LIGHTING_CONSTANTS_HLSLI

#include "shared/pixel_gi.hlsli"

#ifdef SOFTWARE_GI_PIXEL_RADIANCE
ConstantBuffer<PixelLightingConstants> gHit : register(b0);
#elif defined(SOFTWARE_GI_BOUNCE_RADIANCE)
ConstantBuffer<BounceLightingConstants> gHit : register(b0);
#else
ConstantBuffer<SoftwareGiLightingConstants> gHit : register(b0);
#endif

#endif
