#include "common/fullscreen_triangle.hlsli"
#include "lighting/ambientocclusion/ssao_filter.hlsli"

float pixelShader(float4 position : SV_POSITION) : SV_Target
{
    uint width, height;
    gDepth.GetDimensions(width, height);
    return filterAmbientVisibility(int2(position.xy), uint2(width, height));
}
