#ifndef BOREAL_TAA_COMMON_HLSLI
#define BOREAL_TAA_COMMON_HLSLI

#include "postprocess/antialiasing/taa_history.hlsli"
#include "common/static_samplers.hlsli"
#include "common/space_transform.hlsli"

Texture2D<float4> gCurrentColor : register(t0);
Texture2D<float> gCurrentDepth : register(t1);
// Motion maps current UV to previous UV, including the difference between projection jitter offsets.
Texture2D<float2> gMotionVectors : register(t2);
Texture2D<float4> gHistoryColor : register(t3);
Texture2D<float> gHistoryDepth : register(t4);

cbuffer TaaConstants : register(b0)
{
    float2 gCurrentJitterUv;
    float2 gJitterDeltaUv;
    uint gHistoryValid;
    float gNearPlane;
    float gFarPlane;
}

static const float kMinHistoryDepthTolerance = 0.05;
static const float kRelativeHistoryDepthTolerance = 0.002;
static const float kMaxHistoryDepthTolerance = 0.2;
static const float kCurrentFrameWeight = 0.1;
static const float kEdgeCurrentFrameWeight = 0.35;
static const float kEdgeMaxMotionPixels = 0.75;
static const float kEdgeMotionTolerancePixels = 0.1;

struct TaaResult
{
    float4 color;
    float depth;
};

float4 clampHistoryColor(float4 history_color, float3 current_color, float2 current_sample_uv, float2 pixel_size)
{
    float3 min_color = current_color;
    float3 max_color = current_color;

    [unroll]
    for (int y = -1; y <= 1; ++y)
    {
        [unroll]
        for (int x = -1; x <= 1; ++x)
        {
            if (x == 0 && y == 0)
            {
                continue;
            }

            const float2 sample_uv = current_sample_uv + float2(x, y) * pixel_size;
            const float3 sample_color = gCurrentColor.SampleLevel(gLinearClampSampler, sample_uv, 0.0).rgb;
            min_color = min(min_color, sample_color);
            max_color = max(max_color, sample_color);
        }
    }

    return float4(clamp(history_color.rgb, min_color, max_color), history_color.a);
}

bool matchesHistoryDepth(float current_depth, float history_depth)
{
    const float tolerance = clamp(min(current_depth, history_depth) * kRelativeHistoryDepthTolerance,
        kMinHistoryDepthTolerance, kMaxHistoryDepthTolerance);
    return abs(current_depth - history_depth) <= tolerance;
}

bool canReuseEdgeHistory(int2 pixel, int2 dimensions, float history_depth, float2 center_motion_pixels)
{
    if (dot(center_motion_pixels, center_motion_pixels) > kEdgeMaxMotionPixels * kEdgeMaxMotionPixels)
    {
        return false;
    }

    bool has_matching_depth = false;
    [unroll]
    for (int y = -1; y <= 1; ++y)
    {
        [unroll]
        for (int x = -1; x <= 1; ++x)
        {
            const int2 sample_pixel = clamp(pixel + int2(x, y), int2(0, 0), dimensions - 1);
            const int3 sample_coordinates = int3(sample_pixel, 0);
            const float sample_depth = gCurrentDepth.Load(sample_coordinates);
            const float2 sample_motion = gMotionVectors.Load(sample_coordinates);
            const float2 motion_pixels = (sample_motion + gJitterDeltaUv) * float2(dimensions);
            // Coherent motion allows a slow camera pan while a velocity discontinuity can indicate disocclusion.
            const float2 motion_delta = motion_pixels - center_motion_pixels;
            if (sample_depth < 1.0 && dot(motion_delta, motion_delta) > kEdgeMotionTolerancePixels * kEdgeMotionTolerancePixels)
            {
                return false;
            }

            // A nearby sample on the old surface can explain a coverage change caused by jitter.
            const float sample_linear_depth = linearizeDepth(sample_depth, gNearPlane, gFarPlane);
            has_matching_depth = has_matching_depth || matchesHistoryDepth(sample_linear_depth, history_depth);
        }
    }
    return has_matching_depth;
}

TaaResult resolveTaa(uint2 pixel)
{
    const int3 coordinates = int3(pixel, 0);
    uint width, height;
    gCurrentColor.GetDimensions(width, height);
    const float2 pixel_size = rcp(float2(width, height));
    const float2 current_uv = getPixelCenter(int2(pixel)) * pixel_size;
    // Map the stable output pixel center into the jittered source color.
    const float2 current_sample_uv = current_uv + gCurrentJitterUv;

    TaaResult result;
    result.color = gCurrentColor.SampleLevel(gLinearClampSampler, current_sample_uv, 0.0);
    result.color.a = kTaaNoHistory;
    result.depth = gCurrentDepth.Load(coordinates);

    if (gHistoryValid == 0)
    {
        return result;
    }

    const float2 motion_uv = result.depth < 1.0 ? gMotionVectors.Load(coordinates) + gJitterDeltaUv : float2(0.0, 0.0);
    // History is stored on the output grid. Remove the projection jitter from the motion vector.
    const float2 history_uv = current_uv + motion_uv;
    if (!all(history_uv >= 0.0) || !all(history_uv < 1.0))
    {
        result.color.a = kTaaHistoryOffScreen;
        return result;
    }

    const float history_depth = gHistoryDepth.SampleLevel(gPointClampSampler, history_uv, 0.0);
    const float linear_current_depth = linearizeDepth(result.depth, gNearPlane, gFarPlane);
    const float linear_history_depth = linearizeDepth(history_depth, gNearPlane, gFarPlane);
    float current_frame_weight = kCurrentFrameWeight;
    if (!matchesHistoryDepth(linear_current_depth, linear_history_depth))
    {
        const float2 motion_pixels = motion_uv * float2(width, height);
        if (!canReuseEdgeHistory(int2(pixel), int2(width, height), linear_history_depth, motion_pixels))
        {
            result.color.a = kTaaHistoryDepthMismatch;
            return result;
        }
        current_frame_weight = kEdgeCurrentFrameWeight;
    }

    const float4 history_color = gHistoryColor.SampleLevel(gLinearClampSampler, history_uv, 0.0);
    const float4 clamped_history = clampHistoryColor(history_color, result.color.rgb, current_sample_uv, pixel_size);
    result.color.rgb = lerp(clamped_history.rgb, result.color.rgb, current_frame_weight);
    const bool history_clamped = any(history_color.rgb != clamped_history.rgb);
    result.color.a = 1.0 - current_frame_weight + (history_clamped ? kTaaClampedHistoryOffset : 0.0);

    return result;
}

#endif
