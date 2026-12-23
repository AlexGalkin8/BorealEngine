#ifndef BOREAL_SCREEN_SPACE_NOISE_HLSLI
#define BOREAL_SCREEN_SPACE_NOISE_HLSLI

#include "common/blue_noise_2d.hlsli"

static const uint kBlueNoise2D = 1;

float interleavedGradientNoise(int2 pixel)
{
    return frac(52.9829189 * frac(dot(float2(pixel), float2(0.06711056, 0.00583715))));
}

float sampleScreenSpaceNoise(int2 pixel, uint noise_pattern)
{
    [branch]
    if (noise_pattern == kBlueNoise2D)
    {
        return sampleBlueNoise2D(pixel);
    }

    return interleavedGradientNoise(pixel);
}

#endif
