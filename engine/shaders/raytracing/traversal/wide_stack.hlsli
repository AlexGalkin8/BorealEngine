#ifndef BOREAL_WIDE_STACK_HLSLI
#define BOREAL_WIDE_STACK_HLSLI

// Both kernels bind gStack at their own UAV slot and set the spill stride and LDS budget before including this file.
// Callers check capacity before push. Empty stacks return the traversal sentinel.
#include "shared/ray_traversal.hlsli"

static const uint kStackCapacity = kWideStackCapacity;
// Each depth occupies one row. Neighboring lanes access consecutive words at the same depth.
groupshared uint gLocalStack[kGroupSize * kLocalStackSize];

void pushPending(uint address, uint stack_index, uint local_index, inout uint stack_size)
{
    if (stack_size < kLocalStackSize)
    {
        gLocalStack[stack_size * kGroupSize + local_index] = address;
    }
    else
    {
        gStack[(stack_size - kLocalStackSize) * gStackStride + stack_index] = address;
    }
    ++stack_size;
}

uint popPending(uint stack_index, uint local_index, inout uint stack_size)
{
    if (stack_size == 0)
    {
        return kWideInvalid;
    }
    --stack_size;
    if (stack_size < kLocalStackSize)
    {
        return gLocalStack[stack_size * kGroupSize + local_index];
    }
    return gStack[(stack_size - kLocalStackSize) * gStackStride + stack_index];
}

#endif // BOREAL_WIDE_STACK_HLSLI
