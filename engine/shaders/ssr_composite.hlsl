#include "fullscreen_triangle.hlsli"
#include "static_samplers.hlsli"

Texture2D<float4> gOpaqueColor : register(t0);
Texture2D<float4> gReflectionHits : register(t1);
Texture2D<float4> gSpecularIbl : register(t2);
Texture2D<float4> gSpecularResponse : register(t3);

float4 pixelShader(float4 position : SV_POSITION) : SV_Target
{
    const int3 pixel = int3(int2(position.xy), 0);
    const float4 color = gOpaqueColor.Load(pixel);
    const float4 hit = gReflectionHits.Load(pixel);
    if (hit.a <= 0.0)
        return color;

    const float3 specular_ibl = gSpecularIbl.Load(pixel).rgb;
    const float3 response = gSpecularResponse.Load(pixel).rgb;
    const float3 reflected_radiance = gOpaqueColor.SampleLevel(gLinearClampSampler, hit.xy, 0.0).rgb;
    const float3 delta = hit.a * (reflected_radiance * response - specular_ibl);
    return float4(max(color.rgb + delta, 0.0), color.a);
}
