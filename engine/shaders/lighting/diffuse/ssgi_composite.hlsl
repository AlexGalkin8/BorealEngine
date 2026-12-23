#include "common/fullscreen_triangle.hlsli"
#include "common/shader_constants.hlsli"

Texture2D<float4> gIndirectLighting : register(t0);

float4 pixelShader(float4 position : SV_POSITION) : SV_Target
{
    const int3 pixel = int3(int2(position.xy), 0);
    const float3 indirect_lighting = gIndirectLighting.Load(pixel).rgb;
    return float4(indirect_lighting, 0.0);
}
