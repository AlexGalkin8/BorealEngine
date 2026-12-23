#include "common/fullscreen_triangle.hlsli"
#include "postprocess/antialiasing/taa_common.hlsli"

struct TaaOutput
{
    float4 color : SV_Target0;
    float depth : SV_Target1;
};

TaaOutput pixelShader(float4 position : SV_POSITION)
{
    const TaaResult resolved = resolveTaa(uint2(position.xy));
    TaaOutput output;
    output.color = resolved.color;
    output.depth = resolved.depth;
    return output;
}
