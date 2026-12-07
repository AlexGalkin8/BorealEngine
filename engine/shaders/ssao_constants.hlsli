#ifndef BOREAL_SSAO_CONSTANTS_HLSLI
#define BOREAL_SSAO_CONSTANTS_HLSLI

cbuffer AmbientOcclusion : register(b0)
{
    float4x4 gInverseViewProjection;
    float4x4 gViewProjection;
    float gRadius;
    float gVisibilityPower;
    uint gNoisePattern;
    uint gSampleCount;
}

#endif
