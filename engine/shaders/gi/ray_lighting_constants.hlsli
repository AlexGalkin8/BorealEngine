#ifndef BOREAL_RAY_LIGHTING_CONSTANTS_HLSLI
#define BOREAL_RAY_LIGHTING_CONSTANTS_HLSLI

cbuffer SoftwareGiLight : register(b0)
{
    float3 gPointPosition;
    float gPointRadius;
    float3 gPointGain;
    uint gPointShadows;
    float3 gSunDirection;
    uint gSunShadows;
    float3 gSunGain;
    float gSunTraceDistance;
    uint gLightingPadding;
    uint gRayCount;
    uint gTraceSun;
    uint gBounceIndex;
#ifdef SOFTWARE_GI_PIXEL_RADIANCE
    uint gPixelCount;
    uint gAccumulateSamples;
    uint gPixelDenoiser;
    float gViewDepthOffset;
    float3 gViewDepthDirection;
    float gSkyIntensity;
    uint2 gTraceSize;
    uint gUseSsrFallback;
    uint gUseScreenHits;
    uint gHitCacheMask;
#elif defined(SOFTWARE_GI_BOUNCE_RADIANCE)
    float gSkyIntensity;
    uint gMergeSky;
    uint gTerminalBounce;
#endif
}

#endif
