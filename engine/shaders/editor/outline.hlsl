#include "common/fullscreen_triangle.hlsli"

Texture2D<float4> gSelection : register(t0);
Texture2D<float> gSelectedDepth : register(t1);
Texture2D<float> gSceneDepth : register(t2);

float4 pixelShader(float4 position : SV_POSITION) : SV_TARGET
{
    const int3 p = int3(position.xy, 0);
    const float4 selected = gSelection.Load(p);
    if (selected.a == 0.0)
    {
        float edge = 0.0;
        [unroll] for (int i = 1; i <= 2; ++i)
        {
            edge += gSelection.Load(p + int3(i, 0, 0)).a + gSelection.Load(p - int3(i, 0, 0)).a;
            edge += gSelection.Load(p + int3(0, i, 0)).a + gSelection.Load(p - int3(0, i, 0)).a;
        }
        return float4(1.0, 0.72, 0.09, saturate(edge));
    }
    // Both D32 buffers use the same jittered projection and precise mesh transform.
    const bool hidden = gSelectedDepth.Load(p) > gSceneDepth.Load(p);
    return float4(selected.rgb, hidden ? 0.75 : 0.0);
}
