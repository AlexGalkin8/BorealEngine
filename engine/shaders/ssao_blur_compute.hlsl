#include "ssao_filter.hlsli"

RWTexture2D<float> gFilteredVisibility : register(u0);

static const uint kGroupSize = 8;
static const uint kThreadCount = kGroupSize * kGroupSize;
static const uint kTileSize = kGroupSize + 2 * kKernelRadius;
static const uint kTileTexelCount = kTileSize * kTileSize;

struct FilterSample
{
    float3 position;
    float3 normal;
    float inverse_normal_length;
    float visibility;
};

groupshared FilterSample gFilterTile[kTileTexelCount];

FilterSample loadFilterSample(int2 pixel, uint2 dimensions)
{
    FilterSample sample = (FilterSample)0;
    if (any(pixel < 0) || any(pixel >= int2(dimensions)))
    {
        return sample;
    }

    const int3 coordinates = int3(pixel, 0);
    const float depth = gDepth.Load(coordinates);
    const float3 normal = gWorldNormal.Load(coordinates).xyz;
    const float normal_length_squared = dot(normal, normal);
    if (depth >= 1.0 || normal_length_squared <= 0.0)
    {
        return sample;
    }

    sample.position = reconstructWorldPosition(getPixelCenter(pixel), depth, dimensions, gInverseViewProjection);
    sample.normal = normal;
    sample.inverse_normal_length = rsqrt(normal_length_squared);
    sample.visibility = gAmbientVisibility.Load(coordinates);
    return sample;
}

[numthreads(kGroupSize, kGroupSize, 1)]
void computeShader(uint3 thread_id : SV_DispatchThreadID, uint3 group_id : SV_GroupID,
    uint3 local_id : SV_GroupThreadID, uint group_index : SV_GroupIndex)
{
    uint width, height;
    gFilteredVisibility.GetDimensions(width, height);
    const uint2 dimensions = uint2(width, height);
    const int2 tile_origin = int2(group_id.xy * kGroupSize) - kKernelRadius;
    for (uint index = group_index; index < kTileTexelCount; index += kThreadCount)
    {
        const int2 tile_offset = int2(index % kTileSize, index / kTileSize);
        gFilterTile[index] = loadFilterSample(tile_origin + tile_offset, dimensions);
    }

    // Threads outside the output still load the tile before reaching the barrier.
    GroupMemoryBarrierWithGroupSync();

    const uint2 pixel = thread_id.xy;
    if (any(pixel >= dimensions))
    {
        return;
    }

    const int2 center_coord = int2(local_id.xy) + kKernelRadius;
    const FilterSample center = gFilterTile[center_coord.y * kTileSize + center_coord.x];
    if (center.inverse_normal_length == 0.0)
    {
        gFilteredVisibility[pixel] = 1.0;
        return;
    }

    const float3 center_normal = center.normal * center.inverse_normal_length;
    float visibility = 0.0;
    float weight_sum = 0.0;
    [loop]
    for (int y = -kKernelRadius; y <= kKernelRadius; ++y)
    {
        [loop]
        for (int x = -kKernelRadius; x <= kKernelRadius; ++x)
        {
            const int2 offset = int2(x, y);
            const int2 sample_coord = center_coord + offset;
            const FilterSample sample = gFilterTile[sample_coord.y * kTileSize + sample_coord.x];
            if (sample.inverse_normal_length == 0.0)
            {
                continue;
            }

            const float weight = calculateFilterWeight(center.position, center_normal, sample.position, sample.normal,
                sample.inverse_normal_length, offset);
            visibility += sample.visibility * weight;
            weight_sum += weight;
        }
    }

    gFilteredVisibility[pixel] = resolveFilteredVisibility(visibility, weight_sum);
}
