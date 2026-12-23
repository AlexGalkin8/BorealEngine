#ifndef BOREAL_WIDE_STACK_HLSLI
#define BOREAL_WIDE_STACK_HLSLI

// Both kernels bind gStack at their own UAV slot and set the LDS budget before including this file.
// Callers check capacity before push. Empty stacks return the traversal sentinel.
static const uint kStackCapacity = 64;
groupshared uint gLocalStack[kGroupSize * kLocalStackSize];

void pushPending(uint address, uint ray_index, uint local_index, inout uint stack_size)
{
    if (stack_size < kLocalStackSize)
    {
        gLocalStack[local_index * kLocalStackSize + stack_size] = address;
    }
    else
    {
        gStack[ray_index * kStackCapacity + stack_size] = address;
    }
    ++stack_size;
}

uint popPending(uint ray_index, uint local_index, inout uint stack_size)
{
    if (stack_size == 0)
    {
        return kWideInvalid;
    }
    --stack_size;
    if (stack_size < kLocalStackSize)
    {
        return gLocalStack[local_index * kLocalStackSize + stack_size];
    }
    return gStack[ray_index * kStackCapacity + stack_size];
}

#endif // BOREAL_WIDE_STACK_HLSLI
