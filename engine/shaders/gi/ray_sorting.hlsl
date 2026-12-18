#include "gi/software_gi_common.hlsli"
#include "normal_encoding.hlsli"

cbuffer RaySortingConstants : register(b0)
{
    uint gRayCount;
    uint gSortingMode;
    uint gBucketCount;
    uint gPadding0;
    float3 gBoundsMin;
    float gPadding1;
    float3 gInvBoundsSize;
    float gPadding2;
}

static const uint kDirectionOnly = 1;
static const uint kPrefixThreads = 256;
static const uint kMaxBucketsPerThread = 32;

#if defined(RAY_SORT_PREFIX)
RWStructuredBuffer<uint> gBuckets : register(u0);
RWStructuredBuffer<uint> gActiveCount : register(u1);
groupshared uint gThreadSums[kPrefixThreads];

[numthreads(kPrefixThreads, 1, 1)]
void computeShader(uint lane : SV_GroupIndex)
{
    const uint buckets_per_thread = (gBucketCount + kPrefixThreads - 1) / kPrefixThreads;
    const uint first = lane * buckets_per_thread;
    uint local_offsets[kMaxBucketsPerThread];
    uint total = 0;
    for (uint i = 0; i < buckets_per_thread; ++i)
    {
        const uint bucket = first + i;
        local_offsets[i] = total;
        if (bucket < gBucketCount)
        {
            total += gBuckets[bucket];
        }
    }
    gThreadSums[lane] = total;
    GroupMemoryBarrierWithGroupSync();
    for (uint stride = 1; stride < kPrefixThreads; stride *= 2)
    {
        const uint preceding = lane >= stride ? gThreadSums[lane - stride] : 0;
        GroupMemoryBarrierWithGroupSync();
        gThreadSums[lane] += preceding;
        GroupMemoryBarrierWithGroupSync();
    }
    const uint base = lane == 0 ? 0 : gThreadSums[lane - 1];
    for (uint i = 0; i < buckets_per_thread; ++i)
    {
        const uint bucket = first + i;
        if (bucket < gBucketCount)
        {
            // Packing uses the exclusive offsets as per-bucket allocation counters.
            gBuckets[bucket] = base + local_offsets[i];
        }
    }
    if (lane == kPrefixThreads - 1)
    {
        gActiveCount[0] = gThreadSums[lane];
    }
}
#else
StructuredBuffer<SoftwareGiRay> gRays : register(t0);
RWStructuredBuffer<uint> gBuckets : register(u0);
#ifndef RAY_SORT_HISTOGRAM
RWStructuredBuffer<SoftwareGiRay> gCompactRays : register(u1);
RWStructuredBuffer<uint> gCompactIndices : register(u2);
#endif

uint mortonCell(uint3 cell)
{
    uint morton = 0;
    [unroll]
    for (uint bit = 0; bit < 3; ++bit)
    {
        const uint3 xyz = (cell >> bit) & 1u;
        morton |= (xyz.x | (xyz.y << 1) | (xyz.z << 2)) << (bit * 3);
    }
    return morton;
}

uint rayBucket(SoftwareGiRay ray)
{
    const uint direction_size = gSortingMode == kDirectionOnly ? 8u : 4u;
    const float2 encoded = dot(abs(ray.direction), 1.0) > 1e-8 ? encodeOctahedralNormal(ray.direction) : 0.0;
    const uint2 direction = min(uint2(saturate(encoded * 0.5 + 0.5) * direction_size), direction_size - 1);
    const uint direction_bucket = direction.y * direction_size + direction.x;
    if (gSortingMode == kDirectionOnly)
    {
        return direction_bucket;
    }
    // Three Morton bits per axis order an 8 x 8 x 8 grid over the BVH bounds.
    const uint3 cell = min(uint3(saturate((ray.origin - gBoundsMin) * gInvBoundsSize) * 8.0), 7u);
    return mortonCell(cell) * 16 + direction_bucket;
}

uint firstMatchingLane(uint4 matches)
{
    if (matches.x != 0) return uint(firstbitlow(matches.x));
    if (matches.y != 0) return 32u + uint(firstbitlow(matches.y));
    if (matches.z != 0) return 64u + uint(firstbitlow(matches.z));
    return 96u + uint(firstbitlow(matches.w));
}

uint matchingPrefix(uint4 matches, uint lane)
{
    const uint word = lane / 32;
    const uint bit = lane % 32;
    uint prefix = countbits(matches[word] & ((1u << bit) - 1u));
    [unroll]
    for (uint i = 0; i < 4; ++i)
    {
        prefix += i < word ? countbits(matches[i]) : 0u;
    }
    return prefix;
}

[numthreads(128, 1, 1)]
void computeShader(uint3 id : SV_DispatchThreadID)
{
    const uint index = id.x;
#ifdef RAY_SORT_HISTOGRAM
    if (gRayCount == 0)
    {
        if (index < gBucketCount) gBuckets[index] = 0;
        return;
    }
#endif
    if (index >= gRayCount) return;

    const SoftwareGiRay ray = gRays[index];
    if (!(ray.max_t > 0.0))
    {
#ifndef RAY_SORT_HISTOGRAM
        gCompactIndices[index] = kSoftwareGiMiss;
#endif
        return;
    }
    const uint bucket = rayBucket(ray);
    // Merge the allocation of lanes with the same bucket into one atomic operation.
    const uint4 matches = WaveMatch(bucket);
    const uint first_lane = firstMatchingLane(matches);
    const uint wave_count = countbits(matches.x) + countbits(matches.y) + countbits(matches.z) + countbits(matches.w);
    uint offset = 0;
    if (WaveGetLaneIndex() == first_lane)
    {
        InterlockedAdd(gBuckets[bucket], wave_count, offset);
    }
#ifndef RAY_SORT_HISTOGRAM
    offset = WaveReadLaneAt(offset, first_lane);
    const uint compact_index = offset + matchingPrefix(matches, WaveGetLaneIndex());
    gCompactIndices[index] = compact_index;
    gCompactRays[compact_index] = ray;
#endif
}
#endif
