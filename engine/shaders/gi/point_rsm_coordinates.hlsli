#pragma once

#include "space_transform.hlsli"

uint2 getRsmReceiverPixel(uint2 gather_pixel, uint2 gather_size, uint2 viewport_size, uint divisor)
{
    if (divisor != 0)
    {
        return gather_pixel * divisor;
    }

    const float2 viewport_center = getPixelCenter(int2(gather_pixel)) * float2(viewport_size) / float2(gather_size);
    return min(uint2(viewport_center), viewport_size - 1);
}

float2 getRsmGatherPosition(float2 viewport_center, uint2 gather_size, uint2 viewport_size, uint divisor)
{
    if (divisor != 0)
    {
        return (viewport_center - 0.5) / divisor;
    }

    return viewport_center * float2(gather_size) / float2(viewport_size) - 0.5;
}
