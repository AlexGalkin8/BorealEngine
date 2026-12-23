#ifndef BOREAL_SSAO_FILTER_HLSLI
#define BOREAL_SSAO_FILTER_HLSLI

#include "lighting/ambientocclusion/ssao_surface.hlsli"
#include "common/screenspace/screen_space_filter.hlsli"

Texture2D<float> gAmbientVisibility : register(t0);
Texture2D<float> gDepth : register(t1);
Texture2D<float4> gWorldNormal : register(t2);

float resolveFilteredVisibility(float visibility, float weight_sum)
{
    // The center sample contributes a positive weight.
    return pow(saturate(visibility / weight_sum), gVisibilityPower);
}

float filterAmbientVisibility(int2 pixel, uint2 dimensions)
{
    SsaoSurface center;
    if (!loadSsaoSurface(pixel, dimensions, gDepth, gWorldNormal, center))
    {
        return 1.0;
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
            const int2 sample_pixel = pixel + int2(x, y);
            if (any(sample_pixel < 0) || any(sample_pixel >= int2(dimensions)))
            {
                continue;
            }

            SsaoSurface neighbor;
            if (!loadSsaoSurface(sample_pixel, dimensions, gDepth, gWorldNormal, neighbor))
            {
                continue;
            }

            const float weight = calculateFilterWeight(center.position, center_normal, neighbor.position, neighbor.normal,
                neighbor.inverse_normal_length, int2(x, y));
            visibility += gAmbientVisibility.Load(int3(sample_pixel, 0)) * weight;
            weight_sum += weight;
        }
    }

    return resolveFilteredVisibility(visibility, weight_sum);
}

#endif // BOREAL_SSAO_FILTER_HLSLI
