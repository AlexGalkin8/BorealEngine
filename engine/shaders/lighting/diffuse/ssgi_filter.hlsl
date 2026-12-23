#include "shared/diffuse.hlsli"
#include "common/fullscreen_triangle.hlsli"
#include "common/normal_encoding.hlsli"
#include "common/screenspace/screen_space_filter.hlsli"
#include "lighting/surface_material.hlsli"

Texture2D<float4> gIncomingLighting : register(t0);
Texture2D<float> gDepth : register(t1);
Texture2D<float4> gWorldNormal : register(t2);
Texture2D<float4> gBaseColor : register(t3);
Texture2D<float2> gMaterial : register(t4);
Texture2D<float4> gEmissive : register(t5);
Texture2D<float4> gSpecular : register(t6);
#ifdef SSGI_TEMPORAL
Texture2D<float2> gMotionVectors : register(t7);
Texture2D<float4> gHistoryColor : register(t8);
Texture2D<float4> gHistorySurface : register(t9);
#endif

#ifdef SSGI_TEMPORAL
ConstantBuffer<TemporalFilterConstants> gFilter : register(b0);
static const float4x4 gInverseViewProjection = gFilter.inverse_view_projection;
#else
cbuffer SpatialFilter : register(b0)
{
    float4x4 gInverseViewProjection;
}
#endif

struct FilterOutput
{
    float4 lighting : SV_Target0;
#ifdef SSGI_TEMPORAL
    float4 surface : SV_Target1;
#endif
};

#ifdef SSGI_TEMPORAL
static const float kMaxHistoryFrames = 8.0;
static const float kMinHistoryNormalAlignment = 0.90;
static const float kStaticMotionTolerancePixels = 1.5;

float4 sampleSsgiHistory(float2 history_uv, float expected_depth, float3 normal, int2 dimensions, out float confidence)
{
    const float2 texel = history_uv * dimensions - 0.5;
    const int2 base_pixel = int2(floor(texel));
    const float2 fraction = frac(texel);
    const float depth_tolerance = clamp(expected_depth * 0.01, 0.02, 0.12);
    float4 accumulated = 0.0;
    float total_weight = 0.0;
    confidence = 0.0;

    // Validate each bilinear tap before mixing colors across a depth or normal discontinuity.
    [unroll]
    for (int y = 0; y < 2; ++y)
    {
        [unroll]
        for (int x = 0; x < 2; ++x)
        {
            const int2 tap = base_pixel + int2(x, y);
            if (any(tap < 0) || any(tap >= dimensions))
            {
                continue;
            }
            const int3 coordinates = int3(tap, 0);
            const float4 surface = gHistorySurface.Load(coordinates);
            if (surface.x <= 0.0 || abs(surface.x - expected_depth) > depth_tolerance ||
                dot(normal, decodeOctahedralNormal(surface.yz)) < kMinHistoryNormalAlignment)
            {
                continue;
            }
            const float weight = (x == 0 ? 1.0 - fraction.x : fraction.x) * (y == 0 ? 1.0 - fraction.y : fraction.y);
            accumulated += gHistoryColor.Load(coordinates) * weight;
            confidence += surface.w * weight;
            total_weight += weight;
        }
    }

    if (total_weight > 0.0)
    {
        confidence /= total_weight;
        return float4(accumulated.rgb / total_weight, accumulated.a);
    }
    return 0.0;
}

float4 resolveSsgiHistory(float3 current, float3 min_color, float3 max_color, float2 pixel_center, int2 dimensions,
    float3 world_position, float3 normal, inout float confidence)
{
    const float4 previous_clip = mul(gFilter.previous_view_projection, float4(world_position, 1.0));
    if (gFilter.history_valid == 0 || previous_clip.w <= 0.0)
    {
        return float4(current, 1.0);
    }

    // Both history textures use the raster grid of the previous frame, including its projection jitter.
    const float2 current_uv = pixel_center / dimensions;
    const float2 history_uv = current_uv + gMotionVectors.Load(int3(int2(pixel_center), 0));
    const float2 static_uv = ndcToUv(perspectiveDivide(previous_clip).xy);
    const float2 motion_error = abs(history_uv - static_uv) * dimensions;
    // The current world position supplies the previous depth only for static receivers.
    if (any(history_uv < 0.0) || any(history_uv >= 1.0) || any(motion_error > kStaticMotionTolerancePixels))
    {
        return float4(current, 1.0);
    }

    float history_confidence;
    const float4 history = sampleSsgiHistory(history_uv, previous_clip.w, normal, dimensions, history_confidence);
    const float3 margin = max(0.003, current * 0.15);
    const float3 clamped_history = clamp(history.rgb, max(0.0, min_color - margin), max_color + margin);
    const float frame_count = min(history.a + 1.0, kMaxHistoryFrames);
    confidence = lerp(history_confidence, confidence, rcp(frame_count));
    return float4(lerp(clamped_history, current, rcp(frame_count)), frame_count);
}
#endif

FilterOutput pixelShader(float4 position : SV_POSITION)
{
    const int2 pixel = int2(position.xy);
    const int3 coordinates = int3(pixel, 0);
    const float4 center_lighting = gIncomingLighting.Load(coordinates);
    // Альфа помечает валидные диффузные приёмники. Металл и Unlit остаются без вклада.
    if (center_lighting.a <= 0.0)
    {
        return (FilterOutput)0;
    }

    uint width, height;
    gDepth.GetDimensions(width, height);
    const uint2 dimensions = uint2(width, height);
    const float3 center_normal = normalize(gWorldNormal.Load(coordinates).xyz);
    const float center_depth = gDepth.Load(coordinates);
    const float3 center_position = reconstructWorldPosition(position.xy, center_depth, dimensions, gInverseViewProjection);
    const float center_weight = kSpatialWeights[kKernelRadius] * kSpatialWeights[kKernelRadius];
    float4 filtered_lighting = center_lighting * center_weight;
    float weight_sum = center_weight;
    float3 min_lighting = center_lighting.rgb;
    float3 max_lighting = center_lighting.rgb;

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
            filtered_lighting += sample_lighting * weight;
            weight_sum += weight;
            if (weight > 0.0)
            {
                min_lighting = min(min_lighting, sample_lighting.rgb);
                max_lighting = max(max_lighting, sample_lighting.rgb);
            }
        }
    }

    // Окрашиваем усреднённый свет материалом центрального пикселя, сохраняя границы материалов.
    const float3 diffuse_reflectance = loadIndirectDiffuseReflectance(coordinates, gBaseColor.Load(coordinates).rgb,
        gEmissive.Load(coordinates).a, gMaterial, gSpecular);
    const float3 current = diffuse_reflectance * (filtered_lighting.rgb / weight_sum);
    float confidence = saturate(filtered_lighting.a / weight_sum - 1.0);
    FilterOutput output;
#ifdef SSGI_TEMPORAL
    output.lighting = resolveSsgiHistory(current, min_lighting * diffuse_reflectance, max_lighting * diffuse_reflectance,
        position.xy, int2(dimensions), center_position, center_normal, confidence);
    output.surface = float4(linearizeDepth(center_depth, gFilter.near_plane, gFilter.far_plane), encodeOctahedralNormal(center_normal), confidence);
#else
    output.lighting = float4(current, 1.0 + confidence);
#endif
    return output;
}
