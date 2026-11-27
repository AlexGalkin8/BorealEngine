#include "fullscreen_triangle.hlsli"
#include "ssao_sampling.hlsli"

float pixelShader(float4 position : SV_POSITION) : SV_Target
{
    uint width, height;
    gDepth.GetDimensions(width, height);
    return evaluateAmbientVisibility(int2(position.xy), uint2(width, height));
}
