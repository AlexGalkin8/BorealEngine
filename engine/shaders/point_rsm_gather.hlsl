#include "fullscreen_triangle.hlsli"
#include "normal_encoding.hlsli"
#include "ssgi_material.hlsli"

struct RsmVisibilityNode
{
    float3 bounds_min;
    uint escape_index;
    float3 bounds_max;
    uint triangle_info;
};

struct RsmVisibilityTriangle
{
    float3 p0;
    float3 edge1;
    float3 edge2;
};

struct RsmVisibilityRay
{
    float3 origin;
    float3 direction;
    float3 inverse_direction;
    bool3 parallel;
    float min_distance;
    float max_distance;
};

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
static const float kMinRayDirection = 1e-8;
static const float kMinTriangleDeterminant = 1e-9;
static const float kTriangleEdgeTolerance = 1e-6;
static const uint kLeafCountShift = 28;
static const uint kFirstTriangleMask = (1u << kLeafCountShift) - 1u;
static const uint kFirstVisibilityRow = 2;
static const uint kVisibilityTapCount = 4;

Texture2D<float> gDepth : register(t0);
Texture2D<float4> gWorldNormal : register(t1);
Texture2D<float4> gBaseColor : register(t2);
Texture2D<float2> gMaterial : register(t3);
Texture2D<float4> gEmissive : register(t4);
Texture2D<float4> gSpecular : register(t5);
Texture2D<float4> gSamples : register(t6);
StructuredBuffer<RsmVisibilityNode> gVisibilityNodes : register(t7);
StructuredBuffer<RsmVisibilityTriangle> gVisibilityTriangles : register(t8);
Texture2D<float4> gGeometricNormal : register(t9);
#ifdef POINT_RSM_FAST
Texture2D<float2> gMotionVectors : register(t10);
Texture2D<float4> gHistoryColor : register(t11);
Texture2D<float4> gHistorySurface : register(t12);
#endif

cbuffer PointRsmGatherConstants : register(b0)
{
    float4x4 gInverseViewProjection;
#ifdef POINT_RSM_FAST
    float4x4 gPreviousViewProjection;
    float gNearPlane;
    float gFarPlane;
    uint gHistoryValid;
    uint gFrameIndex;
    uint gSampleCount;
    uint gStratumSize;
    uint gGatherDivisor;
    uint gUpdatePattern;
#endif
}

bool intersectsVisibilityBounds(RsmVisibilityRay ray, RsmVisibilityNode node)
{
    const float3 min_offset = node.bounds_min - ray.origin;
    const float3 max_offset = node.bounds_max - ray.origin;
    const bool3 outside_slab = select(min_offset > 0.0, true, max_offset < 0.0);
    if (any(select(ray.parallel, outside_slab, false)))
    {
        return false;
    }

    const float3 t0 = min_offset * ray.inverse_direction;
    const float3 t1 = max_offset * ray.inverse_direction;
    const float3 near_distance = select(ray.parallel, ray.min_distance, min(t0, t1));
    const float3 far_distance = select(ray.parallel, ray.max_distance, max(t0, t1));
    const float entry = max(ray.min_distance, max(near_distance.x, max(near_distance.y, near_distance.z)));
    const float exit = min(ray.max_distance, min(far_distance.x, min(far_distance.y, far_distance.z)));
    return entry <= exit;
}

bool intersectsVisibilityTriangle(RsmVisibilityRay ray, RsmVisibilityTriangle primitive)
{
    const float3 p = cross(ray.direction, primitive.edge2);
    const float determinant = dot(primitive.edge1, p);
    if (abs(determinant) <= kMinTriangleDeterminant)
    {
        return false;
    }

    const float inverse_determinant = rcp(determinant);
    const float3 offset = ray.origin - primitive.p0;
    const float u = dot(offset, p) * inverse_determinant;
    const float3 q = cross(offset, primitive.edge1);
    const float v = dot(ray.direction, q) * inverse_determinant;
    const float distance = dot(primitive.edge2, q) * inverse_determinant;
    return u >= -kTriangleEdgeTolerance && v >= -kTriangleEdgeTolerance && u + v <= 1.0 + kTriangleEdgeTolerance &&
        distance > ray.min_distance && distance < ray.max_distance;
}

bool isRsmOccluded(RsmReceiver receiver, float3 to_emitter, float distance_squared, uint node_count)
{
    if (node_count == 0)
    {
        return false;
    }

    RsmVisibilityRay ray;
    ray.origin = receiver.position;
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
            ray.origin += shift;
            segment -= shift;
            distance = length(segment);
        }
    }
    if (distance <= kReceiverBias + kEmitterBias)
    {
        return false;
    }

    ray.direction = segment / distance;
    ray.parallel = abs(ray.direction) <= kMinRayDirection;
    ray.inverse_direction = rcp(select(ray.parallel, 1.0, ray.direction));
    // Trim both ends so reconstruction precision cannot block the light segment at the endpoints.
    ray.min_distance = kReceiverBias;
    ray.max_distance = distance - kEmitterBias;

    // Nodes are stored in depth-first order. A miss jumps over the entire subtree.
    uint node_index = 0;
    [loop]
    while (node_index < node_count)
    {
        const RsmVisibilityNode node = gVisibilityNodes[node_index];
        if (!intersectsVisibilityBounds(ray, node))
        {
            node_index = node.escape_index;
            continue;
        }

        const uint first_triangle = node.triangle_info & kFirstTriangleMask;
        const uint triangle_count = node.triangle_info >> kLeafCountShift;
        [loop]
        for (uint index = 0; index < triangle_count; ++index)
        {
            if (intersectsVisibilityTriangle(ray, gVisibilityTriangles[first_triangle + index]))
            {
                return true;
            }
        }
        ++node_index;
    }
    return false;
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

void accumulateRsmSample(inout float3 irradiance, uint index, uint first_tap, uint tap_count, RsmReceiver receiver, uint node_count)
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
    irradiance += flux.rgb * (visibility * receiver_cosine_scaled * emitter_cosine_scaled / denominator);
}

#ifdef POINT_RSM_FAST

static const float kMaxHistoryFrames = 32.0;
static const float kMinHistoryNormalAlignment = 0.90;
static const float kStaticMotionTolerancePixels = 1.5;
static const float kMinFreshHistoryWeight = 0.5;

struct FastRsmOutput
{
    float4 lighting : SV_Target0;
    float4 surface : SV_Target1;
};

uint selectRsmSample(uint2 pixel, uint stratum, uint sample_frame, out uint visibility_tap)
{
    uint hash = pixel.x * 73856093u ^ pixel.y * 19349663u ^ stratum * 83492791u;
    hash ^= hash >> 16u;
    hash *= 0x7feb352du;
    hash ^= hash >> 15u;
    hash *= 0x846ca68bu;
    hash ^= hash >> 16u;

    // An odd stride visits every entry in the power-of-two stratum before repeating.
    const uint stride = (hash >> 5u) | 1u;
    const uint offset = (hash + sample_frame * stride) & (gStratumSize - 1u);
    const uint index = stratum * gStratumSize + offset;
    // Cycle the endpoint for each emitter across visits while keeping one visibility ray per selected emitter.
    const uint cycle = sample_frame / gStratumSize;
    visibility_tap = (((hash >> 24u) ^ index) + cycle) & (kVisibilityTapCount - 1u);
    return index;
}

float4 sampleRsmHistory(float2 history_pixel_center, float expected_depth, float3 normal, bool try_reuse, out float4 reusable_history)
{
    uint width, height;
    gHistorySurface.GetDimensions(width, height);
    const int2 dimensions = int2(width, height);
    // History texels map to the full-resolution pixel indices sampled by Gather.
    const float2 history_texel = (history_pixel_center - 0.5) / gGatherDivisor;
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

    return sampleRsmHistory(static_pixel, previous_clip.w, normal, try_reuse, reusable_history);
}

FastRsmOutput pixelShader(float4 position : SV_POSITION)
{
    uint width, height;
    gDepth.GetDimensions(width, height);
    const int2 dimensions = int2(width, height);
    const uint2 gather_pixel = uint2(position.xy);
    const int2 pixel = int2(gather_pixel) * int(gGatherDivisor);
    const int3 coordinates = int3(pixel, 0);
    const float depth = gDepth.Load(coordinates);
    const float3 normal = gWorldNormal.Load(coordinates).xyz;
    if (depth >= 1.0 || dot(normal, normal) <= 0.0)
    {
        return (FastRsmOutput)0;
    }

    const float3 world_position = reconstructWorldPosition(getPixelCenter(pixel), depth, dimensions, gInverseViewProjection);
    const RsmReceiver receiver = makeRsmReceiver(world_position, normal, coordinates);
    const uint kTiles64x16 = 2u;
    const uint2 update_group = gUpdatePattern == kTiles64x16 ? gather_pixel / uint2(64, 16) : gather_pixel;
    const bool try_reuse = gUpdatePattern != 0 && ((update_group.x + update_group.y + gFrameIndex) & 1u) != 0;
    float4 reusable_history;
    const float4 history = loadRsmHistory(world_position, receiver.normal, pixel, dimensions, try_reuse, reusable_history);
    FastRsmOutput output;
    output.surface = float4(linearizeDepth(depth, gNearPlane, gFarPlane), encodeOctahedralNormal(receiver.normal), 1.0);
    [branch]
    if (reusable_history.a > 0.0)
    {
        output.lighting = reusable_history;
        output.surface.w = 0.0;
        return output;
    }

    // A pixel traces every other frame. Using the frame pair keeps its walk through each stratum complete.
    const uint sample_frame = gUpdatePattern != 0 ? gFrameIndex / 2 : gFrameIndex;
    const RsmVisibilityNode root = gVisibilityNodes[0];
    const uint node_count = root.escape_index == 1 && root.triangle_info == 0 ? 0 : root.escape_index;
    float3 irradiance = 0.0;
    [loop]
    for (uint stratum = 0; stratum < gSampleCount; ++stratum)
    {
        uint visibility_tap;
        const uint index = selectRsmSample(pixel, stratum, sample_frame, visibility_tap);
        accumulateRsmSample(irradiance, index, visibility_tap, 1, receiver, node_count);
    }

    // One uniformly sampled emitter represents its full stratum. The resolve applies receiver reflectance.
    irradiance *= gStratumSize * (1.0 / (kPi * kPi));
    const float frame_count = min(history.a + 1.0, kMaxHistoryFrames);
    output.lighting = float4(lerp(history.rgb, irradiance, rcp(frame_count)), frame_count);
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
    const RsmVisibilityNode root = gVisibilityNodes[0];
    const uint node_count = root.escape_index == 1 && root.triangle_info == 0 ? 0 : root.escape_index;
    uint sample_count, row_count;
    gSamples.GetDimensions(sample_count, row_count);
    float3 irradiance = 0.0;
    [loop]
    for (uint index = 0; index < sample_count; ++index)
    {
        // Opposing taps estimate partial visibility with at most two BVH queries per emitter.
        const uint first_tap = ((index >> 2u) ^ index) & 1u;
        accumulateRsmSample(irradiance, index, first_tap, 2, receiver, node_count);
    }

    // Lambertian conversion at the emitter and at the receiver contributes one factor of 1/pi each.
    return float4(irradiance * diffuse * (1.0 / (kPi * kPi)), 1.0);
}

#endif
