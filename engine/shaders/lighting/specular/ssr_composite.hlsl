#include "common/color.hlsli"
#include "common/fullscreen_triangle.hlsli"
#include "common/static_samplers.hlsli"

Texture2D<float4> gOpaqueColor : register(t0);
Texture2D<float4> gReflectionHits : register(t1);
Texture2D<float4> gSpecularIbl : register(t2);
Texture2D<float4> gSpecularResponse : register(t3);
Texture2D<float4> gSoftwareSpecular : register(t4);

cbuffer ReflectionComposite : register(b0)
{
    uint gUseSsr;
    uint gUseSoftwareSpecular;
    uint gOutputMode;
    uint gSoftwareContainsSsr;
}

#ifdef REFLECTION_DEBUG_OUTPUT
static const uint kReflectionSources = 1;
static const uint kSoftwareSpecular = 2;
#endif

float estimateSpecularIblVisibility(int3 pixel, float3 specular_ibl)
{
    // At a silhouette a reduced trace grid may have no sample on the receiver.
    // Estimate visibility from valid reflections without copying their color.
    static const int2 offsets[4] = { int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1) };
    float reflected = 0.0;
    float environment = 0.0;
    float local_light = 0.0;
    float count = 0.0;
    [unroll]
    for (uint i = 0; i < 4; ++i)
    {
        const int3 tap = pixel + int3(offsets[i], 0);
        const float4 local = gSoftwareSpecular.Load(tap);
        const float3 ibl = gSpecularIbl.Load(tap).rgb;
        const float reference = dot(ibl, kLinearRec709LuminanceWeights);
        if (local.a > 0.0 && reference > 1e-5)
        {
            reflected += dot(local.rgb, kLinearRec709LuminanceWeights);
            environment += reference;
            const float3 lit = max(gOpaqueColor.Load(tap).rgb - ibl + local.rgb, 0.0);
            local_light += dot(lit, kLinearRec709LuminanceWeights);
            count += 1.0;
        }
    }

    // Only suppress outliers. A dim reflection beside a lit surface is not
    // sufficient evidence of occlusion, and an isolated pixel keeps its IBL.
    const float visibility = reflected / max(environment, 1e-5);
    const float center = dot(specular_ibl, kLinearRec709LuminanceWeights);
    const float limit = local_light / max(count * center, 1e-5);
    return count > 0.0 ? saturate(max(visibility, limit)) : 1.0;
}

float4 pixelShader(float4 position : SV_POSITION) : SV_Target
{
    const int3 pixel = int3(int2(position.xy), 0);
    const float4 hit = gUseSsr != 0 ? gReflectionHits.Load(pixel) : 0.0;
    const float4 software = gUseSoftwareSpecular != 0 ? gSoftwareSpecular.Load(pixel) : 0.0;
    const bool use_software = software.a > 0.0;
    const bool use_filtered_hybrid = use_software && gSoftwareContainsSsr != 0;
    const float ssr_weight = hit.a;
#ifdef REFLECTION_DEBUG_OUTPUT
    const float software_weight = use_software ? 1.0 - ssr_weight : 0.0;
    if (gOutputMode == kSoftwareSpecular)
    {
        return float4(use_filtered_hybrid ? software.rgb : software_weight * software.rgb, 1.0);
    }
    if (gOutputMode == kReflectionSources)
    {
        const bool has_ibl = any(gSpecularIbl.Load(pixel).rgb > 0.0);
        const float ibl_weight = !use_software && has_ibl ? 1.0 - ssr_weight : 0.0;
        return float4(ssr_weight, software_weight, ibl_weight, 1.0);
    }
#endif
    const float4 color = gOpaqueColor.Load(pixel);
    if (hit.a <= 0.0 && gUseSoftwareSpecular == 0)
    {
        return color;
    }

    const float3 specular_ibl = gSpecularIbl.Load(pixel).rgb;
    float3 replacement = use_software ? software.rgb : specular_ibl;
    [branch]
    if (gUseSoftwareSpecular != 0 && !use_software && hit.a < 1.0 && any(specular_ibl > 0.0))
    {
        replacement *= estimateSpecularIblVisibility(pixel, specular_ibl);
    }

    // Deferred lighting already includes prefiltered specular IBL.
    float3 delta = replacement - specular_ibl;
    // An eligible hybrid pixel already contains the filtered SSR and software mixture.
    // Keep the screen-space fallback when bilateral reconstruction has no compatible sample.
    if (hit.a > 0.0 && !use_filtered_hybrid)
    {
        const float3 response = gSpecularResponse.Load(pixel).rgb;
        const float3 reflected_radiance = gOpaqueColor.SampleLevel(gLinearClampSampler, hit.xy, 0.0).rgb;
        delta += ssr_weight * (reflected_radiance * response - replacement);
    }
    return float4(max(color.rgb + delta, 0.0), color.a);
}
