#include "gi/software_gi_common.hlsli"
#include "space_transform.hlsli"
#include "hemisphere_sampling.hlsli"
#include "shader_constants.hlsli"

Texture2D<float> gDepth : register(t0);
Texture2D<float4> gNormal : register(t1);

#ifdef SOFTWARE_GI_GENERATE_RAYS
RWStructuredBuffer<SoftwareGiRay> gRays : register(u0);
#else
StructuredBuffer<float4> gRadiance : register(t2);
Texture2D<float4> gPreviousLight : register(t3);
Texture2D<float4> gPreviousSurface : register(t4);
RWTexture2D<float4> gLight : register(u0);
RWTexture2D<float4> gSurface : register(u1);
#endif

cbuffer SoftwareGiPixelConstants : register(b0)
{
    float4x4 gInverseViewProjection;
    float4x4 gCurrentViewProjection;
    float4x4 gPreviousViewProjection;
    uint2 gTraceSize;
    uint gSampleOffset;
    uint gHistoryValid;
    float gTraceDistance;
    uint gSampleCount;
}

float2 sampleSequence(uint2 pixel, uint sample_index)
{
    uint hash = (pixel.x * 1597334677u) ^ (pixel.y * 3812015801u);
    hash = (hash ^ (hash >> 16)) * 2246822519u;
    const float2 offset = float2(hash & 65535u, hash >> 16) / 65536.0;
    return frac(offset + float(sample_index) * float2(0.7548776662, 0.5698402909));
}

[numthreads(8, 8, 1)]
void computeShader(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= gTraceSize))
    {
        return;
    }

    uint width, height;
    gDepth.GetDimensions(width, height);
    const float2 source_scale = float2(width, height) / float2(gTraceSize);
    const uint2 pixel = min(uint2((float2(id.xy) + 0.5) * source_scale), uint2(width, height) - 1);
    const float depth = gDepth.Load(int3(pixel, 0));
    const float3 surface_normal = gNormal.Load(int3(pixel, 0)).xyz;
    const float length_squared = dot(surface_normal, surface_normal);
    const bool valid = depth < 1.0 && length_squared > 1e-6;
    const uint index = id.x + id.y * gTraceSize.x;
#ifdef SOFTWARE_GI_GENERATE_RAYS
    // Keep neighboring pixels contiguous for each sample within a batch.
    const uint pixel_count = gTraceSize.x * gTraceSize.y;
    SoftwareGiRay ray = { float3(0.0, 0.0, 0.0), 0.0, float3(0.0, 1.0, 0.0), 0.0 };
    if (valid)
    {
        const float3 p = reconstructWorldPosition(float2(pixel) + 0.5, depth, float2(width, height), gInverseViewProjection);
        const float3 normal = surface_normal * rsqrt(length_squared);
        float3 tangent, bitangent;
        buildOrthonormalBasis(normal, tangent, bitangent);
        ray.origin = p + normal * kSoftwareGiRayBias;
        ray.min_t = kSoftwareGiRayBias;
        ray.max_t = gTraceDistance;
        for (uint sample_index = 0; sample_index < gSampleCount; ++sample_index)
        {
            const float2 xi = sampleSequence(id.xy, gSampleOffset + sample_index);
            const float phi = 2.0 * kPi * xi.y;
            const float radius = sqrt(xi.x);
            ray.direction = normal * sqrt(1.0 - xi.x) + radius * (tangent * cos(phi) + bitangent * sin(phi));
            gRays[index + sample_index * pixel_count] = ray;
        }
    }
    else
    {
        for (uint sample_index = 0; sample_index < gSampleCount; ++sample_index)
        {
            gRays[index + sample_index * pixel_count] = ray;
        }
    }
#else
    float4 light = 0.0;
    float4 surface = 0.0;
    if (valid)
    {
        const float3 p = reconstructWorldPosition(float2(pixel) + 0.5, depth, float2(width, height), gInverseViewProjection);
        const float3 normal = surface_normal * rsqrt(length_squared);
        surface = float4(normal, mul(gCurrentViewProjection, float4(p, 1.0)).w);
        const float current_samples = float(gSampleCount);
        light = float4(gRadiance[index].rgb / current_samples, current_samples);
        if (gHistoryValid != 0)
        {
            const float4 prev_clip = mul(gPreviousViewProjection, float4(p, 1.0));
            const float2 uv = ndcToUv(prev_clip.xy / max(prev_clip.w, 1e-6));
            if (prev_clip.w > 0.0 && all(uv >= 0.0) && all(uv < 1.0))
            {
                const int2 prev_pixel = int2(uv * float2(gTraceSize));
                const float4 previous_surface = gPreviousSurface.Load(int3(prev_pixel, 0));
                const float4 previous_light = gPreviousLight.Load(int3(prev_pixel, 0));
                if (dot(previous_surface.xyz, normal) > 0.94 &&
                    abs(previous_surface.w - prev_clip.w) < max(0.025, 0.015 * prev_clip.w) && previous_light.a > 0.0)
                {
                    const float samples = min(previous_light.a + current_samples, 64.0);
                    light = float4(lerp(previous_light.rgb, light.rgb, current_samples / samples), samples);
                }
            }
        }
    }
    gSurface[id.xy] = surface;
    gLight[id.xy] = light;
#endif
}
