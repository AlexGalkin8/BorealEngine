#include "fullscreen_triangle.hlsli"

Texture2D<float> gSceneDepth : register(t0);
Texture2D<float> gShadowDepth : register(t1);
Texture2D<float4> gWorldNormal : register(t2);

cbuffer ShadowResolve : register(b0)
{
    float4x4 gInverseViewProjection;
    float4x4 gLightViewProjection;
}

static const float kDepthBias = 0.0008;
static const float kNormalBias = 0.018;

float pixelShader(float4 position : SV_POSITION) : SV_Target
{
    const float depth = gSceneDepth.Load(int3(int2(position.xy), 0));
    if (depth >= 1.0)
    {
        return 1.0;
    }

    uint width, height;
    gSceneDepth.GetDimensions(width, height);
    const float3 world = reconstructWorldPosition(position.xy, depth, float2(width, height), gInverseViewProjection);
    const float3 normal = gWorldNormal.Load(int3(int2(position.xy), 0)).xyz;
    const float3 receiver = world + normal * kNormalBias;
    const float3 ndc = homogeneousToCartesian(mul(gLightViewProjection, float4(receiver, 1.0)));
    const float2 uv = ndcToUv(ndc.xy);
    if (any(uv < 0.0) || any(uv >= 1.0) || ndc.z <= 0.0 || ndc.z >= 1.0)
    {
        return 1.0;
    }

    uint shadow_width, shadow_height;
    gShadowDepth.GetDimensions(shadow_width, shadow_height);
    const int2 dimensions = int2(shadow_width, shadow_height);
    const int2 center = int2(uv * dimensions);
    float visibility = 0.0;
    [unroll]
    for (int y = -1; y <= 1; ++y)
    {
        [unroll]
        for (int x = -1; x <= 1; ++x)
        {
            const int2 pixel = center + int2(x, y);
            if (any(pixel < 0) || any(pixel >= dimensions))
            {
                visibility += 1.0;
            }
            else
            {
                visibility += step(ndc.z - kDepthBias, gShadowDepth.Load(int3(pixel, 0)));
            }
        }
    }
    return visibility / 9.0;
}
