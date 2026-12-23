#ifndef BOREAL_CSM_RECEIVER_TILES_HLSLI
#define BOREAL_CSM_RECEIVER_TILES_HLSLI

#include "shared/shadows.hlsli"

static const uint kCascadeCount = kDirectionalShadowCascadeCount;

uint2 getReceiverTile(float2 uv)
{
    return min(uint2(saturate(uv) * kReceiverTiles), kReceiverTiles - 1);
}

uint getReceiverRowIndex(uint cascade, uint row)
{
    return cascade * kReceiverTiles + row;
}

uint makeReceiverColumnMask(uint first, uint last)
{
    return (0xffffffffu << first) & (0xffffffffu >> (kReceiverTiles - 1 - last));
}

void markReceiverTiles(RWBuffer<uint> receiver_rows, uint cascade, uint2 first, uint2 last)
{
    const uint columns = makeReceiverColumnMask(first.x, last.x);
    for (uint row = first.y; row <= last.y; ++row)
    {
        InterlockedOr(receiver_rows[getReceiverRowIndex(cascade, row)], columns);
    }
}

#endif
