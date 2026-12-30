#include "shared/diffuse.hlsli"
#include "lighting/denoising/radiance_range.hlsli"
#include "common/blue_noise_2d.hlsli"
#include "lighting/diffuse/diffuse_sky_sampling.hlsli"
#include "common/hemisphere_sampling.hlsli"
#include "common/normal_encoding.hlsli"
#include "common/space_transform.hlsli"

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
    gSkyIrradiance[pixel] = float4(unpackGiRadiance(filtered), 0.0);
}

#elif defined(SKY_RESAMPLE)
Texture2D<float> gDepth : register(t0);
Texture2D<float4> gWorldNormal : register(t1);
Texture2D<float2> gGeometricNormal : register(t2);
Texture2D<float4> gTraceResult : register(t3);
RWTexture2D<float4> gSkyIrradiance : register(u0);

ConstantBuffer<SkyFilterConstants> gFilter : register(b0);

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
    const float view_z = linearizeDepth(depth, gFilter.near_plane, gFilter.far_plane);
    uint2 trace_size;
    gTraceResult.GetDimensions(trace_size.x, trace_size.y);
    const float2 scale = float2(full_size) / float2(trace_size);
    const int radius = 1;
    const int2 base = int2((float2(pixel) + 0.5) / scale);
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

            const uint2 sample_receiver = getTraceReceiverPixel(uint2(sample_pixel), trace_size, full_size);
            const int3 sample_texel = int3(sample_receiver, 0);
            const float sample_depth = gDepth.Load(sample_texel);
            const float3 sample_world_normal = gWorldNormal.Load(sample_texel).xyz;
            if (sample_depth >= 1.0 || dot(sample_world_normal, sample_world_normal) == 0.0)
            {
                continue;
            }

            const float3 sample_normal = decodeOctahedralNormal(gGeometricNormal.Load(sample_texel));
            const float normal_weight = saturate((dot(normal, sample_normal) - 0.75) * 4.0);
            const float sample_z = linearizeDepth(sample_depth, gFilter.near_plane, gFilter.far_plane);
            const float relative_depth = abs(sample_z - view_z) / max(0.025, view_z * 0.015);
            const float2 delta = (float2(sample_receiver) - float2(pixel)) / max(scale, 1.0);
            // Reject samples across depth or normal discontinuities.
            const float weight = normal_weight * saturate(3.0 - relative_depth) * exp2(-dot(delta, delta) - relative_depth * relative_depth);
            result += gTraceResult.Load(int3(sample_pixel, 0)) * weight;
            weight_sum += weight;
        }
    }

    const float3 sky = result.rgb / max(weight_sum, 1e-5);
    gSkyIrradiance[pixel] = float4(gFilter.filtered != 0 ? unpackGiRadiance(sky) : sky, 0.0);
}

#else
#ifdef SKY_GENERATE_RAYS
Texture2D<float> gDepth : register(t0);
Texture2D<float4> gWorldNormal : register(t1);
Texture2D<float2> gGeometricNormal : register(t2);
RWStructuredBuffer<RayTracingRay> gRays : register(u0);
#else
StructuredBuffer<RayTracingRay> gRays : register(t0);
StructuredBuffer<RayTracingHit> gHits : register(t1);
Texture2D<float4> gEnvironment : register(t2);
#ifdef SKY_ADAPTIVE_RESOLVE
StructuredBuffer<uint> gRepresentative : register(t3);
#endif
RWTexture2D<float4> gSkyIrradiance : register(u0);
#endif

#ifdef SKY_GENERATE_RAYS
ConstantBuffer<DiffuseSkyRayConstants> gSkyRays : register(b0);
static const SkyBatch gBatch = gSkyRays.batch;
#else
ConstantBuffer<SkyBatch> gBatch : register(b0);
#endif

static const float kOriginBias = 0.015;
static const float kMinDistance = 0.001;

[numthreads(8, 8, 1)]
void computeShader(uint2 receiver : SV_DispatchThreadID)
{
    if (any(receiver >= uint2(gBatch.width, gBatch.height)))
    {
        return;
    }

    const uint pixel_index = receiver.y * gBatch.width + receiver.x;
    const uint sample_stride = gBatch.width * gBatch.height;
#ifdef SKY_GENERATE_RAYS
    uint2 full_size;
    gDepth.GetDimensions(full_size.x, full_size.y);
    const uint2 full_pixel = getTraceReceiverPixel(receiver, uint2(gBatch.width, gBatch.height), full_size);
    const int3 texel = int3(full_pixel, 0);
    const float depth = gDepth.Load(texel);
    const float3 world_normal = gWorldNormal.Load(texel).xyz;
    if (depth >= 1.0 || dot(world_normal, world_normal) == 0.0)
    {
        // Radeon Rays receives a fixed batch size. A zero-length ray occupies an unused slot.
        const RayTracingRay invalid = { float3(0.0, 0.0, 0.0), 0.0, float3(0.0, 1.0, 0.0), 0.0 };
        for (uint sample_index = 0; sample_index < gBatch.sample_count; ++sample_index)
        {
            gRays[sample_index * sample_stride + pixel_index] = invalid;
        }
        return;
    }

    const float3 geometric_normal = decodeOctahedralNormal(gGeometricNormal.Load(texel));
    const float3 shading_normal = correctRayShadingNormal(world_normal, geometric_normal);
    const float3 world_position = reconstructWorldPosition(getPixelCenter(int2(full_pixel)), depth, full_size, gSkyRays.inverse_view_projection);
    const float3 origin = world_position + geometric_normal * kOriginBias;
    const float inverse_ray_count = rcp(float(gBatch.rays_per_pixel));
    const float2 phase = float(gSkyRays.sample_index & 255u) * float2(0.75487767, 0.56984029);
    // Oversampled trace texels can map to the same G-buffer pixel; give each its own sequence.
    const float azimuth_offset = gSkyRays.jitter_rays != 0 ? frac(sampleBlueNoise2D(int2(receiver)) + phase.x) : 0.0;
    const float radial_offset = gSkyRays.jitter_rays != 0 ? frac(sampleBlueNoise2D(int2(receiver) + int2(19, 37)) + phase.y) : 0.0;

    // The fixed pattern starts at the pole. Jitter shifts samples inside their respective strata.
    for (uint sample_index = 0; sample_index < gBatch.sample_count; ++sample_index)
    {
        // Preserve the full sequence even though buffer indices restart at zero.
        const uint stratum = gBatch.first_sample + sample_index;
        const float radius_squared = (float(stratum) + radial_offset) * inverse_ray_count;
        const float azimuth = float(reversebits(stratum)) * (1.0 / 4294967296.0) + 0.25 * inverse_ray_count;
        const RayTracingRay ray = generateDiffuseRay(origin, shading_normal, geometric_normal,
            float2(radius_squared, azimuth + azimuth_offset), kMinDistance, gSkyRays.trace_distance);
        gRays[sample_index * sample_stride + pixel_index] = ray;
    }
#else
    uint source_index = pixel_index;
#ifdef SKY_ADAPTIVE_RESOLVE
    source_index = gRepresentative[pixel_index];
#endif
    if (gRays[source_index].min_t == 0.0)
    {
        gSkyIrradiance[receiver] = 0.0;
        return;
    }

    // Carry the unscaled sum. Apply intensity and normalize only after the final window.
    float3 visible_radiance = gBatch.first_sample != 0 ? gSkyIrradiance[receiver].rgb : 0.0;
    for (uint sample_index = 0; sample_index < gBatch.sample_count; ++sample_index)
    {
        const uint index = sample_index * sample_stride + source_index;
        const RayTracingRay ray = gRays[index];
        visible_radiance += sampleUnoccludedSky(gEnvironment, ray, gHits[index].instance);
    }
    // The cosine-weighted PDF cancels Lambert's cosine / pi. Occluded rays contribute zero.
    if (gBatch.first_sample + gBatch.sample_count == gBatch.rays_per_pixel)
    {
        visible_radiance *= gBatch.sky_intensity / float(gBatch.rays_per_pixel);
    }
    gSkyIrradiance[receiver] = float4(visible_radiance, 0.0);
#endif
}
#endif
