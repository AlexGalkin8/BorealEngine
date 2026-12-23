#include "lighting/indirect/raytraced_gi.hlsli"
#include "common/space_transform.hlsli"
#include "common/hemisphere_sampling.hlsli"
#include "common/shader_constants.hlsli"

Texture2D<float> gDepth : register(t0);
Texture2D<float4> gNormal : register(t1);

#ifdef SOFTWARE_GI_GENERATE_RAYS
#include "common/normal_encoding.hlsli"
Texture2D<float2> gGeometricNormal : register(t2);
RWStructuredBuffer<RayTracingRay> gRays : register(u0);
#ifdef SOFTWARE_GI_SPECULAR
#include "lighting/pbr_lighting.hlsli"
#include "lighting/surface_material.hlsli"
Texture2D<float4> gBaseColor : register(t3);
Texture2D<float2> gMaterial : register(t4);
Texture2D<float4> gEmissive : register(t5);
Texture2D<float4> gSpecular : register(t6);
Texture2D<float4> gSsrHits : register(t7);
RWStructuredBuffer<float4> gSpecularWeights : register(u1);
#endif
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
    uint gHistorySampleLimit;
    float gTraceDistance;
    uint gSampleCount;
    float gCameraX;
    float gCameraY;
    float gCameraZ;
    uint gSpecularAntiAliasing;
    uint gUseSsrFallback;
}

float2 sampleSequence(uint2 pixel, uint sample_index)
{
    uint hash = (pixel.x * 1597334677u) ^ (pixel.y * 3812015801u);
    hash = (hash ^ (hash >> 16)) * 2246822519u;
    const float2 offset = float2(hash & 65535u, hash >> 16) / 65536.0;
    return frac(offset + float(sample_index) * float2(0.7548776662, 0.5698402909));
}

#if defined(SOFTWARE_GI_GENERATE_RAYS) && defined(SOFTWARE_GI_SPECULAR)
// Sample the visible GGX normals in tangent space, then transform the half vector back to world space.
float3 sampleVisibleGgxNormal(float3 view, float alpha, float2 random)
{
    const float3 stretched_view = normalize(float3(alpha * view.xy, max(view.z, kMinSpecularNdotV)));
    const float tangent_length_squared = dot(stretched_view.xy, stretched_view.xy);
    const float3 tangent = tangent_length_squared > 0.0
        ? float3(-stretched_view.y, stretched_view.x, 0.0) * rsqrt(tangent_length_squared)
        : float3(1.0, 0.0, 0.0);
    const float3 bitangent = cross(stretched_view, tangent);
    const float radius = sqrt(random.x);
    float sine, cosine;
    sincos(2.0 * kPi * random.y, sine, cosine);
    const float x = radius * cosine;
    const float y = lerp(sqrt(max(0.0, 1.0 - x * x)), radius * sine, 0.5 * (1.0 + stretched_view.z));
    const float3 stretched_normal = x * tangent + y * bitangent + sqrt(max(0.0, 1.0 - x * x - y * y)) * stretched_view;
    return normalize(float3(alpha * stretched_normal.xy, max(0.0, stretched_normal.z)));
}
#endif

[numthreads(8, 8, 1)]
void computeShader(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= gTraceSize))
    {
        return;
    }

    uint width, height;
    gDepth.GetDimensions(width, height);
    const uint2 pixel = getTraceReceiverPixel(id.xy, gTraceSize, uint2(width, height));
    const float depth = gDepth.Load(int3(pixel, 0));
    const float4 normal_data = gNormal.Load(int3(pixel, 0));
    const float3 surface_normal = normal_data.xyz;
    const float length_squared = dot(surface_normal, surface_normal);
    bool valid = depth < 1.0 && length_squared > 1e-6;
#if defined(SOFTWARE_GI_GENERATE_RAYS) && defined(SOFTWARE_GI_SPECULAR)
    const int3 texel = int3(pixel, 0);
    const float occlusion = gEmissive.Load(texel).a;
    const float4 base_color = gBaseColor.Load(texel);
    valid = valid && !isGBufferUnlit(occlusion) && base_color.a > 0.0;
    // Confident SSR hits already have a reflection. Disabled rays skip BVH traversal and secondary ray generation.
    if (gUseSsrFallback != 0 && gSsrHits.Load(texel).a >= kSoftwareSpecularSsrMinConfidence)
    {
        valid = false;
    }
#endif
    const uint index = id.x + id.y * gTraceSize.x;
#ifdef SOFTWARE_GI_GENERATE_RAYS
    // Keep neighboring pixels contiguous for each sample within a batch.
    const uint pixel_count = gTraceSize.x * gTraceSize.y;
    RayTracingRay ray = { float3(0.0, 0.0, 0.0), 0.0, float3(0.0, 1.0, 0.0), 0.0 };
    if (valid)
    {
        const float3 p = reconstructWorldPosition(float2(pixel) + 0.5, depth, float2(width, height), gInverseViewProjection);
        const float3 surface_unit = surface_normal * rsqrt(length_squared);
        const float3 face_normal = decodeOctahedralNormal(gGeometricNormal.Load(int3(pixel, 0)));
#ifdef SOFTWARE_GI_SPECULAR
        const float3 view = normalize(float3(gCameraX, gCameraY, gCameraZ) - p);
        const float3 normal = correctSpecularNormal(surface_unit, face_normal, view);
        const float2 material = gMaterial.Load(texel);
        const float4 specular = gSpecular.Load(texel);
        const float3 f0 = materialF0(base_color.rgb, material.g, specular);
        const float roughness = max(kMinPbrRoughness, max(material.r, gSpecularAntiAliasing != 0 ? normal_data.w : 0.0));
        const float alpha = roughness * roughness;
        float3 tangent, bitangent;
        buildOrthonormalBasis(normal, tangent, bitangent);
#else
        const float3 normal = correctRayShadingNormal(surface_unit, face_normal);
#endif
        ray.origin = p + face_normal * kRayOriginBias;
        ray.min_t = kRayOriginBias;
        ray.max_t = gTraceDistance;
        for (uint sample_index = 0; sample_index < gSampleCount; ++sample_index)
        {
            const float2 xi = sampleSequence(id.xy, gSampleOffset + sample_index);
            const uint sample_address = index + sample_index * pixel_count;
#ifdef SOFTWARE_GI_SPECULAR
            const float3 local_view = float3(dot(view, tangent), dot(view, bitangent), dot(view, normal));
            const float3 local_half = sampleVisibleGgxNormal(local_view, alpha, xi);
            const float3 half_dir = local_half.x * tangent + local_half.y * bitangent + local_half.z * normal;
            ray.direction = reflect(-view, half_dir);
            const float n_dot_l = dot(normal, ray.direction);
            const bool visible = n_dot_l > 0.0 && dot(face_normal, ray.direction) > 0.0 && local_view.z > 0.0;
            ray.max_t = visible ? gTraceDistance : 0.0;
            // Visible-normal PDF cancels GGX D, view masking, and the hemisphere cosine.
            const float3 weight = visible ? fresnelSchlick(f0, dot(view, half_dir)) * maskingSmithGGX(n_dot_l, alpha) * occlusion : 0.0;
            // Preserve material roughness for cache eligibility, independent of specular anti-aliasing.
            gSpecularWeights[sample_address] = float4(weight, saturate(material.r));
#else
            ray = generateDiffuseRay(ray.origin, normal, face_normal, xi, kRayOriginBias, gTraceDistance);
#endif
            gRays[sample_address] = ray;
        }
    }
    else
    {
        for (uint sample_index = 0; sample_index < gSampleCount; ++sample_index)
        {
            gRays[index + sample_index * pixel_count] = ray;
#ifdef SOFTWARE_GI_SPECULAR
            gSpecularWeights[index + sample_index * pixel_count] = 0.0;
#endif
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
        if (gHistorySampleLimit != 0)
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
                    const float samples = min(previous_light.a + current_samples, max(current_samples, float(gHistorySampleLimit)));
                    light = float4(lerp(previous_light.rgb, light.rgb, current_samples / samples), samples);
                }
            }
        }
    }
    gSurface[id.xy] = surface;
    gLight[id.xy] = light;
#endif
}
