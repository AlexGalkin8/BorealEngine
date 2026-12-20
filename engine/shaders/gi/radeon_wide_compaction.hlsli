#ifndef RADEON_WIDE_COMPACTION_HLSLI
#define RADEON_WIDE_COMPACTION_HLSLI

// Pack valid rays within the thread group before traversal. The permutation
// occupies the currently unused LDS stack and keeps the original hit indices.
uint compactLocalRays(uint index, uint ray_count, uint local_index)
{
    bool is_active = false;
    if (index < ray_count)
    {
        is_active = gRays[index].max_t > 0.0;
        if (!is_active)
        {
            gHits[index] = kWideInvalid;
        }
    }
    if (local_index == 0)
    {
        gLocalStack[kGroupSize] = 0;
    }
    GroupMemoryBarrierWithGroupSync();

    const uint wave_count = WaveActiveCountBits(is_active);
    const uint wave_rank = WavePrefixCountBits(is_active);
    uint wave_base = 0;
    if (WaveIsFirstLane() && wave_count != 0)
    {
        InterlockedAdd(gLocalStack[kGroupSize], wave_count, wave_base);
    }
    wave_base = WaveReadLaneFirst(wave_base);
    if (is_active)
    {
        gLocalStack[wave_base + wave_rank] = index;
    }
    GroupMemoryBarrierWithGroupSync();

    const uint ordered_index = local_index < gLocalStack[kGroupSize] ? gLocalStack[local_index] : kWideInvalid;
    // Each lane must consume its permutation entry before the stack is reused.
    GroupMemoryBarrierWithGroupSync();
    return ordered_index;
}

#endif
