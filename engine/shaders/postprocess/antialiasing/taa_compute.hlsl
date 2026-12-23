#include "postprocess/antialiasing/taa_common.hlsli"

RWTexture2D<float4> gOutputColor : register(u0);
RWTexture2D<float> gOutputDepth : register(u1);

[numthreads(8, 8, 1)]
void computeShader(uint3 thread_id : SV_DispatchThreadID)
{
    uint width, height;
    gOutputColor.GetDimensions(width, height);
    if (thread_id.x >= width || thread_id.y >= height)
    {
        return;
    }

    const uint2 pixel = thread_id.xy;
    const TaaResult resolved = resolveTaa(pixel);
    gOutputColor[pixel] = resolved.color;
    gOutputDepth[pixel] = resolved.depth;
}
