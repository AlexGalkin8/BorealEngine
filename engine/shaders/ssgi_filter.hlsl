#include "fullscreen_triangle.hlsli"
#include "screen_space_filter.hlsli"
#include "ssgi_material.hlsli"

Texture2D<float4> gIncomingLighting : register(t0);
Texture2D<float> gDepth : register(t1);
Texture2D<float4> gWorldNormal : register(t2);
Texture2D<float4> gBaseColor : register(t3);
Texture2D<float2> gMaterial : register(t4);
Texture2D<float4> gEmissive : register(t5);
Texture2D<float4> gSpecular : register(t6);

cbuffer SsgiFilterConstants : register(b0)
{
    float4x4 gInverseViewProjection;
}

float4 pixelShader(float4 position : SV_POSITION) : SV_Target
{
    const int2 pixel = int2(position.xy);
    const int3 coordinates = int3(pixel, 0);
    const float4 center_lighting = gIncomingLighting.Load(coordinates);
    // Альфа помечает валидные диффузные приёмники. Металл и Unlit остаются без вклада.
    if (center_lighting.a <= 0.0)
    {
        return 0.0;
    }

    uint width, height;
    gDepth.GetDimensions(width, height);
    const uint2 dimensions = uint2(width, height);
    const float3 center_normal = normalize(gWorldNormal.Load(coordinates).xyz);
    const float3 center_position = reconstructWorldPosition(position.xy, gDepth.Load(coordinates), dimensions, gInverseViewProjection);
    const float center_weight = kSpatialWeights[kKernelRadius] * kSpatialWeights[kKernelRadius];
    float3 filtered_lighting = center_lighting.rgb * center_weight;
    float weight_sum = center_weight;

    // Как в SSAO, учитываем расстояние до касательной плоскости и близость нормалей, чтобы сохранить границы.
    [loop]
    for (int y = -kKernelRadius; y <= kKernelRadius; ++y)
    {
        [loop]
        for (int x = -kKernelRadius; x <= kKernelRadius; ++x)
        {
            const int2 offset = int2(x, y);
            const int2 sample_pixel = pixel + offset;
            if (all(offset == 0) || any(sample_pixel < 0) || any(sample_pixel >= int2(dimensions)))
            {
                continue;
            }

            const int3 sample_coordinates = int3(sample_pixel, 0);
            const float4 sample_lighting = gIncomingLighting.Load(sample_coordinates);
            if (sample_lighting.a <= 0.0)
            {
                continue;
            }

            const float sample_depth = gDepth.Load(sample_coordinates);
            const float3 sample_normal = gWorldNormal.Load(sample_coordinates).xyz;
            const float3 sample_position = reconstructWorldPosition(getPixelCenter(sample_pixel), sample_depth, dimensions, gInverseViewProjection);
            const float weight = calculateFilterWeight(center_position, center_normal, sample_position, sample_normal,
                rsqrt(dot(sample_normal, sample_normal)), offset);
            filtered_lighting += sample_lighting.rgb * weight;
            weight_sum += weight;
        }
    }

    // Окрашиваем усреднённый свет материалом центрального пикселя, сохраняя границы материалов.
    const float3 diffuse_reflectance = calculateSsgiDiffuseReflectance(gBaseColor.Load(coordinates).rgb, gMaterial.Load(coordinates).g,
        gSpecular.Load(coordinates), gEmissive.Load(coordinates).a);
    return float4(diffuse_reflectance * (filtered_lighting / weight_sum), 1.0);
}
