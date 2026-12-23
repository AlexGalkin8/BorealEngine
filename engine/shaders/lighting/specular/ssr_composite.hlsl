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
    const float3 replacement = use_software ? software.rgb : specular_ibl;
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
