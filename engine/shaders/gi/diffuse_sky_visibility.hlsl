#include "blue_noise_2d.hlsli"
#include "gi/diffuse_sky_sampling.hlsli"
#include "hemisphere_sampling.hlsli"
#include "normal_encoding.hlsli"
#include "space_transform.hlsli"

// Half-resolution texels use an actual full-resolution G-buffer sample.
uint2 getSkyReceiverPixel(uint2 texel, uint receiver_stride, uint2 full_size)
{
    return min(texel * receiver_stride + receiver_stride / 2, full_size - 1);
}

#ifdef SKY_UNPACK_NRD
Texture2D<float> gDepth : register(t0);
Texture2D<float4> gWorldNormal : register(t1);
Texture2D<float4> gDenoisedSky : register(t2);
RWTexture2D<float4> gSkyIrradiance : register(u0);

[numthreads(8, 8, 1)]
void computeShader(uint2 pixel : SV_DispatchThreadID)
{
    uint2 size;
    gSkyIrradiance.GetDimensions(size.x, size.y);
    if (any(pixel >= size))
    {
        return;
    }
    const int3 texel = int3(pixel, 0);
    const float3 normal = gWorldNormal.Load(texel).xyz;
    const bool valid = gDepth.Load(texel) < 1.0 && dot(normal, normal) > 1e-6;
    const float3 filtered = valid ? max(gDenoisedSky.Load(texel).rgb, 0.0) : 0.0;
    gSkyIrradiance[pixel] = float4(filtered, 0.0);
}

#elif defined(SKY_UPSAMPLE)
Texture2D<float> gDepth : register(t0);
Texture2D<float4> gWorldNormal : register(t1);
Texture2D<float2> gGeometricNormal : register(t2);
Texture2D<float4> gTraceResult : register(t3);
RWTexture2D<float4> gSkyIrradiance : register(u0);

cbuffer SkyFilterConstants : register(b0)
{
    float gNear;
    float gFar;
}

[numthreads(8, 8, 1)]
void computeShader(uint2 pixel : SV_DispatchThreadID)
{
    uint2 full_size;
    gSkyIrradiance.GetDimensions(full_size.x, full_size.y);
    if (any(pixel >= full_size))
    {
        return;
    }

    const int3 center = int3(pixel, 0);
    const float depth = gDepth.Load(center);
    const float3 world_normal = gWorldNormal.Load(center).xyz;
    if (depth >= 1.0 || dot(world_normal, world_normal) == 0.0)
    {
        gSkyIrradiance[pixel] = 0.0;
        return;
    }

    const float3 normal = decodeOctahedralNormal(gGeometricNormal.Load(center));
    const float view_z = linearizeDepth(depth, gNear, gFar);
    uint2 trace_size;
    gTraceResult.GetDimensions(trace_size.x, trace_size.y);
    const uint receiver_stride = 2;
    const int radius = 1;
    const int2 base = int2(pixel / receiver_stride);
    float4 result = 0.0;
    float weight_sum = 0.0;
    [unroll]
    for (int y = -radius; y <= radius; ++y)
    {
        [unroll]
        for (int x = -radius; x <= radius; ++x)
        {
            const int2 sample_pixel = base + int2(x, y);
            if (any(sample_pixel < 0) || any(sample_pixel >= int2(trace_size)))
            {
                continue;
            }

            const uint2 sample_receiver = getSkyReceiverPixel(uint2(sample_pixel), receiver_stride, full_size);
            const int3 sample_texel = int3(sample_receiver, 0);
            const float sample_depth = gDepth.Load(sample_texel);
            const float3 sample_world_normal = gWorldNormal.Load(sample_texel).xyz;
            if (sample_depth >= 1.0 || dot(sample_world_normal, sample_world_normal) == 0.0)
            {
                continue;
            }

            const float3 sample_normal = decodeOctahedralNormal(gGeometricNormal.Load(sample_texel));
            const float normal_weight = saturate((dot(normal, sample_normal) - 0.75) * 4.0);
            const float relative_depth = abs(linearizeDepth(sample_depth, gNear, gFar) - view_z) / max(0.025, view_z * 0.015);
            const float2 delta = (float2(sample_receiver) - float2(pixel)) * 0.5;
            // Reject samples across depth or normal discontinuities.
            const float weight = normal_weight * saturate(3.0 - relative_depth) * exp2(-dot(delta, delta) - relative_depth * relative_depth);
            result += gTraceResult.Load(int3(sample_pixel, 0)) * weight;
            weight_sum += weight;
        }
    }

    result.a = 0.0;
    gSkyIrradiance[pixel] = result / max(weight_sum, 1e-5);
}

#elif defined(SKY_CLIP_SHARED_PRIMARY)
RWStructuredBuffer<SoftwareGiRay> gSharedRays : register(u0);
RWStructuredBuffer<SoftwareGiHit> gSharedHits : register(u1);
StructuredBuffer<float3> gVertices : register(t0);

cbuffer ClipSharedPrimary : register(b0)
{
    uint gRayCount;
    float gGiDistance;
}

[numthreads(64, 1, 1)]
void computeShader(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gRayCount)
    {
        return;
    }
    SoftwareGiRay ray = gSharedRays[id.x];
    SoftwareGiHit hit = gSharedHits[id.x];
    ray.max_t = min(ray.max_t, gGiDistance);
    if (ray.max_t > 0.0 && hit.instance != kSoftwareGiMiss && softwareGiHitDistance(gVertices, ray, hit) > ray.max_t)
    {
        hit.instance = kSoftwareGiMiss;
    }
    gSharedRays[id.x] = ray;
    gSharedHits[id.x] = hit;
}

#else
#ifdef SKY_GENERATE_RAYS
Texture2D<float> gDepth : register(t0);
Texture2D<float4> gWorldNormal : register(t1);
Texture2D<float2> gGeometricNormal : register(t2);
RWStructuredBuffer<SoftwareGiRay> gRays : register(u0);
#else
StructuredBuffer<SoftwareGiRay> gRays : register(t0);
StructuredBuffer<uint> gHits : register(t1);
Texture2D<float4> gEnvironment : register(t2);
#ifdef SKY_RESOLVE_SHARED_PRIMARY
StructuredBuffer<SoftwareGiRay> gSharedRays : register(t3);
StructuredBuffer<SoftwareGiHit> gSharedHits : register(t4);
StructuredBuffer<float3> gVertices : register(t5);
#endif
RWTexture2D<float4> gSkyIrradiance : register(u0);
#endif

cbuffer SkyVisibilityConstants : register(b0)
{
#ifdef SKY_GENERATE_RAYS
    float4x4 gInverseViewProjection;
#endif
    uint gFirstRow;
    uint gRowCount;
    uint gRaysPerPixel;
    float gTraceDistance;
#ifdef SKY_GENERATE_RAYS
    uint gTraceWidth;
    uint gReceiverStride;
    uint gJitterRays;
    uint gSampleIndex;
    uint gPartitionMode;
    uint gPartitionFrame;
#endif
}

static const float kOriginBias = 0.015;
static const float kMinDistance = 0.001;

[numthreads(8, 8, 1)]
void computeShader(uint2 receiver : SV_DispatchThreadID)
{
#ifdef SKY_GENERATE_RAYS
    const uint trace_width = gTraceWidth;
#else
    uint trace_width, trace_height;
    gSkyIrradiance.GetDimensions(trace_width, trace_height);
#endif
    if (receiver.x >= trace_width || receiver.y >= gRowCount)
    {
        return;
    }

    const uint2 pixel = uint2(receiver.x, gFirstRow + receiver.y);
    const uint pixel_index = receiver.y * trace_width + receiver.x;
    const uint sample_stride = trace_width * gRowCount;
#ifdef SKY_GENERATE_RAYS
    uint2 full_size;
    gDepth.GetDimensions(full_size.x, full_size.y);
    const uint2 full_pixel = getSkyReceiverPixel(pixel, gReceiverStride, full_size);
    // Both generators partition the same cosine-weighted sequence.
    const uint partition = gPartitionMode == 0 ? 0 : diffuseSkySharedSample(pixel, gPartitionFrame, gRaysPerPixel);
    const uint ray_count = gPartitionMode == 2 ? 1 : gRaysPerPixel - min(gPartitionMode, 1u);
    const int3 texel = int3(full_pixel, 0);
    const float depth = gDepth.Load(texel);
    const float3 world_normal = gWorldNormal.Load(texel).xyz;
    if (depth >= 1.0 || dot(world_normal, world_normal) == 0.0)
    {
        // Radeon Rays receives a fixed batch size. A zero-length ray occupies an unused slot.
        const SoftwareGiRay invalid = { float3(0.0, 0.0, 0.0), 0.0, float3(0.0, 1.0, 0.0), 0.0 };
        for (uint sample_index = 0; sample_index < ray_count; ++sample_index)
        {
            gRays[sample_index * sample_stride + pixel_index] = invalid;
        }
        return;
    }

    const float3 geometric_normal = decodeOctahedralNormal(gGeometricNormal.Load(texel));
    const float3 world_position = reconstructWorldPosition(getPixelCenter(int2(full_pixel)), depth, full_size, gInverseViewProjection);
    const float3 origin = world_position + geometric_normal * kOriginBias;
    float3 tangent, bitangent;
    // Sample visibility around the mesh normal so texture detail stays in diffuse shading.
    buildOrthonormalBasis(geometric_normal, tangent, bitangent);
    const float inverse_ray_count = rcp(float(gRaysPerPixel));
    const float2 phase = float(gSampleIndex & 255u) * float2(0.75487767, 0.56984029);
    const float azimuth_offset = gJitterRays != 0 ? frac(sampleBlueNoise2D(int2(full_pixel)) + phase.x) : 0.0;
    const float radial_offset = gJitterRays != 0 ? frac(sampleBlueNoise2D(int2(full_pixel) + int2(19, 37)) + phase.y) : 0.0;

    // The fixed pattern starts at the pole. Jitter shifts samples inside their respective strata.
    for (uint sample_index = 0; sample_index < ray_count; ++sample_index)
    {
        const uint stratum = gPartitionMode == 2 ? partition : sample_index + uint(gPartitionMode == 1 && sample_index >= partition);
        const float radius_squared = (float(stratum) + radial_offset) * inverse_ray_count;
        const float azimuth = float(reversebits(stratum)) * (1.0 / 4294967296.0) + 0.25 * inverse_ray_count;
        const float angle = 2.0 * kPi * (azimuth + azimuth_offset);
        const float3 direction = sampleDiffuseSkyDirection(geometric_normal, tangent, bitangent, radius_squared, angle);
        const float max_distance = dot(direction, geometric_normal) > 0.0 ? gTraceDistance : 0.0;
        const SoftwareGiRay ray = { origin, kMinDistance, direction, max_distance };
        gRays[sample_index * sample_stride + pixel_index] = ray;
    }
#else
#ifdef SKY_RESOLVE_SHARED_PRIMARY
    const uint shared_index = pixel.y * trace_width + pixel.x;
    const SoftwareGiRay pole_ray = gSharedRays[shared_index];
#else
    const SoftwareGiRay pole_ray = gRays[pixel_index];
#endif
    if (pole_ray.min_t == 0.0)
    {
        gSkyIrradiance[pixel] = 0.0;
        return;
    }

    float3 visible_radiance = 0.0;
    uint ray_count = gRaysPerPixel;
#ifdef SKY_RESOLVE_SHARED_PRIMARY
    --ray_count;
    const SoftwareGiHit shared_hit = gSharedHits[shared_index];
    uint occluder = shared_hit.instance;
    if (occluder != kSoftwareGiMiss && pole_ray.max_t > gTraceDistance &&
        softwareGiHitDistance(gVertices, pole_ray, shared_hit) > gTraceDistance)
    {
        occluder = kSoftwareGiMiss;
    }
    visible_radiance = sampleUnoccludedSky(gEnvironment, pole_ray, occluder);
#endif
    for (uint sample_index = 0; sample_index < ray_count; ++sample_index)
    {
        const uint index = sample_index * sample_stride + pixel_index;
        const SoftwareGiRay ray = gRays[index];
        visible_radiance += sampleUnoccludedSky(gEnvironment, ray, gHits[index]);
    }
    // The cosine-weighted PDF cancels Lambert's cosine / pi. Occluded rays contribute zero.
    gSkyIrradiance[pixel] = float4(visible_radiance / float(gRaysPerPixel), 0.0);
#endif
}
#endif
