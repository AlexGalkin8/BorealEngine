#include "common/fullscreen_triangle.hlsli"

Texture2D<float> gSceneDepth : register(t0);
Texture2D<float> gShadowDepth : register(t1);
Texture2D<float4> gWorldNormal : register(t2);

#include "lighting/shadows/shadow_resolve_constants.hlsli"

float2 pixelShader(float4 position : SV_POSITION) : SV_Target
{
    const int3 pixel = int3(int2(position.xy), 0);
    const float depth = gSceneDepth.Load(pixel);
    if (depth >= 1.0)
        return float2(1.0, 0.0);

    uint width, height;
    gSceneDepth.GetDimensions(width, height);
    const float3 world = reconstructWorldPosition(position.xy, depth, float2(width, height), gResolve.inverse_view_projection);
    const float3 normal = gWorldNormal.Load(pixel).xyz;
    const float view_depth = linearizeDepth(depth, gResolve.sampling.camera_near, gResolve.sampling.camera_far);
    return float2(evaluateDirectionalShadow(gShadowDepth, gResolve.sampling, world, normal, view_depth), 0.0);
}
