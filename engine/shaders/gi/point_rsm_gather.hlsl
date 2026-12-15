#include "fullscreen_triangle.hlsli"
#include "normal_encoding.hlsli"
#include "gi/point_rsm_coordinates.hlsli"
#include "gi/rsm_bvh.hlsli"
#include "shader_constants.hlsli"
#include "gi/ssgi_material.hlsli"

struct RsmReceiver
{
    float3 position;
    float3 normal;
    float3 geometric_normal;
    float smooth_surface_offset;
};

static const float kReceiverBias = 0.006;
static const float kEmitterBias = 0.012;
static const float kSmoothSurfaceOffsetScale = 0.5;
static const float kMaxSmoothSurfaceOffset = 0.012;
static const float kMaxOffsetFractionOfRay = 0.05;
static const float kOffsetGrazingCosine = 0.25;
static const uint kFirstVisibilityRow = 2;
static const uint kVisibilityTapCount = 4;

Texture2D<float> gDepth : register(t0);
Texture2D<float4> gWorldNormal : register(t1);
Texture2D<float4> gBaseColor : register(t2);
Texture2D<float2> gMaterial : register(t3);
Texture2D<float4> gEmissive : register(t4);
Texture2D<float4> gSpecular : register(t5);
Texture2D<float4> gSamples : register(t6);
StructuredBuffer<BvhNode> gVisibilityTlasNodes : register(t7);
StructuredBuffer<BvhTriangle> gVisibilityBlasTriangles : register(t8);
Texture2D<float4> gGeometricNormal : register(t9);
#ifdef POINT_RSM_FAST
Texture2D<float2> gMotionVectors : register(t10);
Texture2D<float4> gHistoryColor : register(t11);
Texture2D<float4> gHistorySurface : register(t12);
#endif
StructuredBuffer<BvhNode> gVisibilityBlasNodes : register(t13);
StructuredBuffer<RsmBvhInstance> gVisibilityInstances : register(t14);

cbuffer PointRsmGatherConstants : register(b0)
{
    float4x4 gInverseViewProjection;
#ifdef POINT_RSM_FAST
    float4x4 gPreviousViewProjection;
    float gNearPlane;
    float gFarPlane;
    uint gHistoryValid;
    uint gFrameIndex;
    uint gSamplesPerLight;
    uint gLightCount;
    uint gGatherDivisor;
    uint gUpdatePattern;
    uint gPoolSize;
    uint2 gGatherSize;
#else
    uint gActiveSampleCount;
#endif
    uint gUseVisibility;
}

bool isRsmOccluded(RsmReceiver receiver, float3 to_emitter, float distance_squared, uint node_count)
{
    if (node_count == 0)
    {
        return false;
    }

    float3 ray_origin = receiver.position;
    float3 segment = to_emitter;
    float distance = sqrt(distance_squared);
    if (distance > kReceiverBias + kEmitterBias && receiver.smooth_surface_offset > 0.0)
    {
        const float geometric_cosine = dot(receiver.geometric_normal, to_emitter) / distance;
        if (geometric_cosine < kOffsetGrazingCosine)
        {
            // Trace from the smooth surface near the terminator. Keep the emitter endpoint and the form factor fixed.
            const float limit = min(kMaxSmoothSurfaceOffset, distance * kMaxOffsetFractionOfRay);
            const float height = min(receiver.smooth_surface_offset * kSmoothSurfaceOffsetScale, limit);
            const float weight = 1.0 - smoothstep(0.0, kOffsetGrazingCosine, geometric_cosine);
            const float3 shift = receiver.geometric_normal * (height * weight);
            ray_origin += shift;
            segment -= shift;
            distance = length(segment);
        }
    }
    if (distance <= kReceiverBias + kEmitterBias)
    {
        return false;
    }

    // Trim both ends so reconstruction precision cannot block the light segment at the endpoints.
    const BvhRay ray = makeBvhRay(ray_origin, segment / distance, kReceiverBias, distance - kEmitterBias);
    return traceRsmBvhAny(gVisibilityTlasNodes, gVisibilityBlasNodes, gVisibilityBlasTriangles, gVisibilityInstances, ray, node_count);
}

RsmReceiver makeRsmReceiver(float3 position, float3 normal, int3 pixel)
{
    RsmReceiver receiver;
    receiver.position = position;
    receiver.normal = normalize(normal);
    const float4 geometry = gGeometricNormal.Load(pixel);
    receiver.geometric_normal = decodeOctahedralNormal(geometry.xy);
    receiver.smooth_surface_offset = geometry.z;
    return receiver;
}

float calculateRsmVisibility(uint index, uint first_tap, uint tap_count, RsmReceiver receiver, float3 to_emitter, uint node_count)
{
    if (node_count == 0)
    {
        return 1.0;
    }

    uint visible_taps = 0;
    bool tested_center = false;
    bool center_visible = false;
    for (uint offset = 0; offset < tap_count; ++offset)
    {
        const uint tap = first_tap + 2u * offset;
        const float4 endpoint = gSamples.Load(int3(index, kFirstVisibilityRow + tap, 0));
        const bool use_center = endpoint.w == 0.0;
        bool visible = center_visible;
        if (!use_center || !tested_center)
        {
            const float3 segment = use_center ? to_emitter : endpoint.xyz - receiver.position;
            visible = !isRsmOccluded(receiver, segment, dot(segment, segment), node_count);
            // Taps outside the captured patch reuse one center query and keep their original share of the flux.
            if (use_center)
            {
                tested_center = true;
                center_visible = visible;
            }
        }
        visible_taps += visible ? 1u : 0u;
    }
    return float(visible_taps) / float(tap_count);
}

struct RsmIrradiance
{
    float3 rgb;
#ifdef POINT_RSM_REBLUR
    float2 weighted_distance;
#endif
};

void accumulateRsmSample(inout RsmIrradiance irradiance, uint index, uint first_tap, uint tap_count, RsmReceiver receiver, uint node_count)
{
    const float4 emitter = gSamples.Load(int3(index, 0, 0));
    const float3 to_emitter = emitter.xyz - receiver.position;
    const float receiver_cosine_scaled = dot(receiver.normal, to_emitter);
    if (emitter.w <= 0.0 || receiver_cosine_scaled <= 0.0)
    {
        return;
    }

    const float4 flux = gSamples.Load(int3(index, 1, 0));
    const uint packed_normal = uint(flux.a);
    const float2 oct = float2(packed_normal & 1023, packed_normal >> 10) * (2.0 / 1023.0) - 1.0;
    const float emitter_cosine_scaled = dot(decodeOctahedralNormal(oct), -to_emitter);
    const float distance_squared = dot(to_emitter, to_emitter);
    if (emitter_cosine_scaled <= 0.0)
    {
        return;
    }

    // A finite emitter footprint keeps the point-sample form factor bounded near the receiver.
    const float denominator = max(distance_squared, 1e-6) * (distance_squared + emitter.w);
    const float visibility = calculateRsmVisibility(index, first_tap, tap_count, receiver, to_emitter, node_count);
    const float3 contribution = flux.rgb * (visibility * receiver_cosine_scaled * emitter_cosine_scaled / denominator);
    irradiance.rgb += contribution;
#ifdef POINT_RSM_REBLUR
    const float weight = dot(contribution, float3(0.2126, 0.7152, 0.0722));
    irradiance.weighted_distance += float2(weight * sqrt(distance_squared), weight);
#endif
}

#ifdef POINT_RSM_FAST

static const float kMinHistoryNormalAlignment = 0.90;
static const float kStaticMotionTolerancePixels = 1.5;
static const float kMinFreshHistoryWeight = 0.5;

struct FastRsmOutput
{
    float4 lighting : SV_Target0;
    float4 surface : SV_Target1;
};

uint selectRsmSample(uint2 pixel, uint stratum, uint stratum_begin, uint stratum_size, uint sample_frame, out uint visibility_tap)
{
    uint hash = pixel.x * 73856093u ^ pixel.y * 19349663u ^ stratum * 83492791u;
    hash ^= hash >> 16u;
    hash *= 0x7feb352du;
    hash ^= hash >> 15u;
    hash *= 0x846ca68bu;
    hash ^= hash >> 16u;

    // An odd stride visits each candidate in a power-of-two stratum before repeating.
    const uint mask = stratum_size - 1u;
    const uint stride = (hash >> 5u) | 1u;
    const uint offset = (hash + sample_frame * stride) & mask;
    const uint index = stratum_begin + offset;
    // Cycle the endpoint for each emitter across visits while keeping one visibility ray per selected emitter.
    const uint cycle = sample_frame / stratum_size;
    visibility_tap = (((hash >> 24u) ^ index) + cycle) & (kVisibilityTapCount - 1u);
    return index;
}

float4 sampleRsmHistory(float2 history_pixel_center, uint2 full_dimensions, float expected_depth, float3 normal,
    bool try_reuse, out float4 reusable_history)
{
    const int2 dimensions = int2(gGatherSize);
    // History texels map to the full-resolution pixel indices sampled by Gather.
    const float2 history_texel = getRsmGatherPosition(history_pixel_center, gGatherSize, full_dimensions, gGatherDivisor);
    const int2 base_pixel = int2(floor(history_texel));
    const float2 fraction = frac(history_texel);
    const float depth_tolerance = clamp(expected_depth * 0.01, 0.02, 0.12);
    float4 accumulated = 0.0;
    float weight_sum = 0.0;
    float4 fresh = 0.0;
    float fresh_weight = 0.0;

    [unroll]
    for (int y = 0; y <= 1; ++y)
    {
        [unroll]
        for (int x = 0; x <= 1; ++x)
        {
            const int2 tap = base_pixel + int2(x, y);
            const float spatial_weight = (x == 0 ? 1.0 - fraction.x : fraction.x) * (y == 0 ? 1.0 - fraction.y : fraction.y);
            if (any(tap < 0) || any(tap >= dimensions) || spatial_weight <= 0.0)
            {
                continue;
            }

            const int3 coordinates = int3(tap, 0);
            const float4 surface = gHistorySurface.Load(coordinates);
            const float depth_error = abs(surface.x - expected_depth) / depth_tolerance;
            const float normal_alignment = dot(normal, decodeOctahedralNormal(surface.yz));
            if (surface.x <= 0.0 || depth_error >= 1.0 || normal_alignment <= kMinHistoryNormalAlignment)
            {
                continue;
            }

            const float depth_weight = 1.0 - smoothstep(0.5, 1.0, depth_error);
            const float normal_weight = smoothstep(kMinHistoryNormalAlignment, 0.98, normal_alignment);
            const float weight = spatial_weight * depth_weight * normal_weight;
            const float4 lighting = gHistoryColor.Load(coordinates) * weight;
            accumulated += lighting;
            weight_sum += weight;
            if (try_reuse && surface.w > 0.0)
            {
                fresh += lighting;
                fresh_weight += weight;
            }
        }
    }

    // Reprojected taps may cross update groups during motion. Reuse only taps that traced last frame.
    reusable_history = fresh_weight >= kMinFreshHistoryWeight ? fresh / fresh_weight : 0.0;
    return weight_sum > 0.0 ? float4(accumulated.rgb / weight_sum, accumulated.a) : 0.0;
}

float4 loadRsmHistory(float3 receiver, float3 normal, int2 pixel, int2 full_dimensions, bool try_reuse, out float4 reusable_history)
{
    reusable_history = 0.0;
    if (gHistoryValid == 0)
    {
        return 0.0;
    }

    const float4 previous_clip = mul(gPreviousViewProjection, float4(receiver, 1.0));
    if (previous_clip.w <= 0.0)
    {
        return 0.0;
    }

    const float2 motion = gMotionVectors.Load(int3(pixel, 0));
    const float2 history_pixel = getPixelCenter(pixel) + motion * full_dimensions;
    const float2 static_pixel = ndcToUv(perspectiveDivide(previous_clip).xy) * full_dimensions;
    if (any(history_pixel < 0.0) || any(history_pixel >= float2(full_dimensions)) ||
        any(static_pixel < 0.0) || any(static_pixel >= float2(full_dimensions)) ||
        any(abs(history_pixel - static_pixel) > kStaticMotionTolerancePixels))
    {
        return 0.0;
    }

    return sampleRsmHistory(static_pixel, uint2(full_dimensions), previous_clip.w, normal, try_reuse, reusable_history);
}

FastRsmOutput pixelShader(float4 position : SV_POSITION)
{
    uint width, height;
    gDepth.GetDimensions(width, height);
    const int2 dimensions = int2(width, height);
    const uint2 gather_pixel = uint2(position.xy);
    const int2 pixel = int2(getRsmReceiverPixel(gather_pixel, gGatherSize, uint2(dimensions), gGatherDivisor));
    const int3 coordinates = int3(pixel, 0);
    const float depth = gDepth.Load(coordinates);
    const float3 normal = gWorldNormal.Load(coordinates).xyz;
    if (depth >= 1.0 || dot(normal, normal) <= 0.0)
    {
        return (FastRsmOutput)0;
    }

    const float3 world_position = reconstructWorldPosition(getPixelCenter(pixel), depth, dimensions, gInverseViewProjection);
    const RsmReceiver receiver = makeRsmReceiver(world_position, normal, coordinates);
    FastRsmOutput output;
    output.surface = float4(linearizeDepth(depth, gNearPlane, gFarPlane), encodeOctahedralNormal(receiver.normal), 1.0);
#ifndef POINT_RSM_REBLUR
    const uint kTiles64x16 = 2u;
    const uint2 update_group = gUpdatePattern == kTiles64x16 ? gather_pixel / uint2(64, 16) : gather_pixel;
    const bool try_reuse = gUpdatePattern != 0 && ((update_group.x + update_group.y + gFrameIndex) & 1u) != 0;
    float4 reusable_history;
    const float4 history = loadRsmHistory(world_position, receiver.normal, pixel, dimensions, try_reuse, reusable_history);
    [branch]
    if (reusable_history.a > 0.0)
    {
        output.lighting = reusable_history;
        output.surface.w = 0.0;
        return output;
    }

    // A pixel traces every other frame. Using the frame pair keeps its walk through each stratum complete.
    const uint sample_frame = gUpdatePattern != 0 ? gFrameIndex / 2 : gFrameIndex;
#else
    const uint sample_frame = gFrameIndex;
#endif
    const uint node_count = gUseVisibility != 0 ? gVisibilityTlasNodes[0].escape_index : 0;
    RsmIrradiance irradiance = (RsmIrradiance)0;
    const uint stratum_size = gPoolSize / gSamplesPerLight;
    [loop]
    for (uint light_index = 0; light_index < gLightCount; ++light_index)
    {
        const uint light_pool_start = light_index * gPoolSize;
        RsmIrradiance light_irradiance = (RsmIrradiance)0;
        [loop]
        for (uint stratum = 0; stratum < gSamplesPerLight; ++stratum)
        {
            const uint stratum_begin = light_pool_start + stratum * stratum_size;
            uint visibility_tap;
            const uint index = selectRsmSample(pixel, light_pool_start + stratum, stratum_begin, stratum_size, sample_frame, visibility_tap);
            accumulateRsmSample(light_irradiance, index, visibility_tap, 1, receiver, node_count);
        }
        // Each sampled emitter represents the number of candidates in its stratum.
        irradiance.rgb += light_irradiance.rgb * stratum_size;
#ifdef POINT_RSM_REBLUR
        irradiance.weighted_distance += light_irradiance.weighted_distance * stratum_size;
#endif
    }

    // The resolve applies receiver reflectance.
    irradiance.rgb *= 1.0 / (kPi * kPi);
#ifdef POINT_RSM_REBLUR
    // Approximate the first diffuse bounce distance using the visible emitters that carry energy.
    const float normalization = 3.0 + 0.1 * output.surface.x;
    const float hit_distance = irradiance.weighted_distance.y > 0.0
        ? clamp(irradiance.weighted_distance.x / (irradiance.weighted_distance.y * normalization), 1e-4, 1.0)
        : 1.0;
    output.lighting = float4(irradiance.rgb, hit_distance);
#else
    const float frame_count = min(history.a + 1.0, kMaxRsmHistoryFrames);
    output.lighting = float4(lerp(history.rgb, irradiance.rgb, rcp(frame_count)), frame_count);
#endif
    return output;
}

#else

float4 pixelShader(float4 position : SV_POSITION) : SV_Target
{
    const int3 coordinates = int3(int2(position.xy), 0);
    const float depth = gDepth.Load(coordinates);
    const float3 normal = gWorldNormal.Load(coordinates).xyz;
    const float3 diffuse = calculateSsgiDiffuseReflectance(gBaseColor.Load(coordinates).rgb, gMaterial.Load(coordinates).g,
        gSpecular.Load(coordinates), gEmissive.Load(coordinates).a);
    if (depth >= 1.0 || dot(normal, normal) <= 0.0 || all(diffuse <= 0.0))
    {
        return 0.0;
    }

    uint width, height;
    gDepth.GetDimensions(width, height);
    const float3 world_position = reconstructWorldPosition(position.xy, depth, float2(width, height), gInverseViewProjection);
    const RsmReceiver receiver = makeRsmReceiver(world_position, normal, coordinates);
    const uint node_count = gUseVisibility != 0 ? gVisibilityTlasNodes[0].escape_index : 0;
    RsmIrradiance irradiance = (RsmIrradiance)0;
    [loop]
    for (uint index = 0; index < gActiveSampleCount; ++index)
    {
        // Opposing taps estimate partial visibility with at most two BVH queries per emitter.
        const uint first_tap = ((index >> 2u) ^ index) & 1u;
        accumulateRsmSample(irradiance, index, first_tap, 2, receiver, node_count);
    }

    // Lambertian conversion at the emitter and at the receiver contributes one factor of 1/pi each.
    return float4(irradiance.rgb * diffuse * (1.0 / (kPi * kPi)), 1.0);
}

#endif
