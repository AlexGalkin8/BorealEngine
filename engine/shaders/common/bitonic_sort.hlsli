#ifndef BOREAL_BITONIC_SORT_HLSLI
#define BOREAL_BITONIC_SORT_HLSLI

static const uint kSortThreadCount = 256;
static const uint kSortCapacity = 1024;
static const uint kInvalidSortEntry = 0xFFFFFFFFu;

groupshared uint2 gSortEntries[kSortCapacity];

uint getBitonicPaddedCount(uint count)
{
    return count <= 1 ? 1 : 1u << (firstbithigh(count - 1) + 1);
}

bool sortEntryComesBefore(uint2 a, uint2 b)
{
    return a.x < b.x || (a.x == b.x && a.y < b.y);
}

void sortBitonicEntries(uint lane, uint padded_count)
{
    GroupMemoryBarrierWithGroupSync();
    for (uint size = 2; size <= padded_count; size <<= 1)
    {
        for (uint stride = size >> 1; stride > 0; stride >>= 1)
        {
            for (uint pair = lane; pair < padded_count / 2; pair += kSortThreadCount)
            {
                const uint low = 2 * pair - (pair & (stride - 1));
                const uint high = low + stride;
                const uint2 a = gSortEntries[low];
                const uint2 b = gSortEntries[high];
                const bool ascending = (low & size) == 0;
                if (ascending ? sortEntryComesBefore(b, a) : sortEntryComesBefore(a, b))
                {
                    gSortEntries[low] = b;
                    gSortEntries[high] = a;
                }
            }
            GroupMemoryBarrierWithGroupSync();
        }
    }
}

#endif
