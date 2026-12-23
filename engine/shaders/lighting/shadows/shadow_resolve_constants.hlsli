#ifndef BOREAL_SHADOW_RESOLVE_CONSTANTS_HLSLI
#define BOREAL_SHADOW_RESOLVE_CONSTANTS_HLSLI

#include "lighting/shadows/directional_shadow_sampling.hlsli"

cbuffer ShadowResolve : register(b0)
{
    float4x4 gInverseViewProjection;
    DirectionalShadowSamplingConstants gDirectionalShadow;
}

#endif // BOREAL_SHADOW_RESOLVE_CONSTANTS_HLSLI
