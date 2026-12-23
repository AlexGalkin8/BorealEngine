#ifndef BOREAL_SHADOW_RESOLVE_CONSTANTS_HLSLI
#define BOREAL_SHADOW_RESOLVE_CONSTANTS_HLSLI

#include "shared/shadows.hlsli"
#include "lighting/shadows/directional_shadow_sampling.hlsli"

ConstantBuffer<ShadowResolveConstants> gResolve : register(b0);

#endif // BOREAL_SHADOW_RESOLVE_CONSTANTS_HLSLI
