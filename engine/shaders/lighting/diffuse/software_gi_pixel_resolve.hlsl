#include "shared/pixel_gi.hlsli"
#include "common/fullscreen_triangle.hlsli"
#include "common/space_transform.hlsli"
#include "lighting/denoising/radiance_range.hlsli"
#include "lighting/surface_material.hlsli"

Texture2D<float> gDepth : register(t0);
Texture2D<float4> gNormal : register(t1);
Texture2D<float4> gBaseColor : register(t2);
Texture2D<float2> gMaterial : register(t3);
Texture2D<float4> gEmissive : register(t4);
Texture2D<float4> gSpecular : register(t5);
Texture2D<float4> gLight : register(t6);
Texture2D<float4> gSurface : register(t7);
#ifdef SOFTWARE_GI_SPECULAR
#include "lighting/denoising/specular_denoising.hlsli"
Texture2D<float4> gSpecularResponse : register(t8);
#endif

ConstantBuffer<ResolveConstants> gResolve : register(b0);

float4 pixelShader(float4 position : SV_POSITION) : SV_Target
{
    const int3 pixel = int3(int2(position.xy), 0);
    const float depth = gDepth.Load(pixel);
    const float4 albedo = gBaseColor.Load(pixel);
    const float ao = gEmissive.Load(pixel).a;
    const float3 n = gNormal.Load(pixel).xyz;
    if (depth >= 1.0 || albedo.a == 0.0 || isGBufferUnlit(ao) || dot(n, n) < 1e-6)
    {
        return 0.0;
    }

    const float3 normal = normalize(n);
    const float view_z = linearizeDepth(depth, gResolve.near_plane, gResolve.far_plane);
    uint width, height;
    gLight.GetDimensions(width, height);
    uint output_width, output_height;
    gDepth.GetDimensions(output_width, output_height);
    const float2 trace_scale = float2(width, height) / float2(output_width, output_height);
    const float2 source_scale = float2(output_width, output_height) / float2(width, height);
    const int2 base = int2(position.xy * trace_scale);
    float3 irradiance = 0.0;
    float weight_sum = 0.0;
#ifdef SOFTWARE_GI_SPECULAR
    const float roughness = gMaterial.Load(pixel).r;
#endif
    [unroll]
    for (int y = -1; y <= 1; ++y)
    {
        [unroll]
        for (int x = -1; x <= 1; ++x)
        {
            const int2 sample_pixel = base + int2(x, y);
            if (any(sample_pixel < 0) || any(sample_pixel >= int2(width, height)))
            {
                continue;
            }
            const float4 surface = gSurface.Load(int3(sample_pixel, 0));
            if (surface.w <= 0.0)
            {
                continue;
            }
            const float plane_weight = saturate((dot(normal, surface.xyz) - 0.75) * 4.0);
            const float relative_depth = abs(surface.w - view_z) / max(0.025, view_z * 0.015);
            const uint2 receiver = min(uint2((float2(sample_pixel) + 0.5) * source_scale), uint2(output_width, output_height) - 1);
            const float2 delta = (float2(receiver) + 0.5 - position.xy) * trace_scale;
            float weight = plane_weight * exp2(-dot(delta, delta) - relative_depth * relative_depth);
#ifdef SOFTWARE_GI_SPECULAR
            const float tap_roughness = gMaterial.Load(int3(receiver, 0)).r;
            const float roughness_weight = saturate(1.0 - abs(tap_roughness - roughness) * 8.0);
            weight *= roughness_weight * exp2(-dot(delta, delta) * lerp(8.0, 0.0, roughness));
#endif
            irradiance += gLight.Load(int3(sample_pixel, 0)).rgb * weight;
            weight_sum += weight;
        }
    }
    if (gResolve.reblur != 0)
    {
        const float luma_minus_cg = irradiance.x - irradiance.z;
        irradiance = max(float3(luma_minus_cg + irradiance.y, irradiance.x + irradiance.z, luma_minus_cg - irradiance.y), 0.0);
#ifdef SOFTWARE_GI_SPECULAR
        irradiance *= getSpecularDenoiserModulation(gSpecularResponse.Load(pixel).rgb);
#endif
    }
    // Restore scene units after the linear filter, before writing the material-weighted result.
    irradiance = unpackGiRadiance(irradiance) / max(weight_sum, 1e-5);
#ifdef SOFTWARE_GI_SPECULAR
    return weight_sum > 1e-5 ? float4(min(irradiance, kMaxFiniteHalf), 1.0) : 0.0;
#else
    const float3 diffuse = loadIndirectDiffuseReflectance(pixel, albedo.rgb, ao, gMaterial, gSpecular);
    return float4(min(diffuse * irradiance, kMaxFiniteHalf), 0.0);
#endif
}
