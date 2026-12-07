#include "fullscreen_triangle.hlsli"

Texture2D<float4> gIndirectLighting : register(t0);

float4 pixelShader(float4 position : SV_POSITION) : SV_Target
{
    return float4(gIndirectLighting.Load(int3(int2(position.xy), 0)).rgb, 0.0);
}
