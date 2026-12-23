#include "lighting/ambientocclusion/ssao_sampling.hlsli"

RWTexture2D<float> gAmbientVisibility : register(u0);

[numthreads(8, 8, 1)]
void computeShader(uint3 thread_id : SV_DispatchThreadID)
{
    uint width, height;
    gAmbientVisibility.GetDimensions(width, height);
    const uint2 dimensions = uint2(width, height);
    const uint2 pixel = thread_id.xy;
    if (any(pixel >= dimensions))
    {
        return;
    }

    gAmbientVisibility[pixel] = evaluateAmbientVisibility(int2(pixel), dimensions);
}
