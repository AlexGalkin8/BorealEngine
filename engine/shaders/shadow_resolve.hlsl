#include "fullscreen_triangle.hlsli"

Texture2D<float> gSceneDepth : register(t0);
Texture2D<float> gShadowDepth : register(t1);
Texture2D<float4> gWorldNormal : register(t2);

cbuffer ShadowResolve : register(b0)
{
    float4x4 gInverseViewProjection;
    float4 gLightProjectionRows[9];
    float4 gSplitDepthsAndBlend;
    float4 gDepthBiasesAndNormalBias;
    float gCameraNear;
    float gCameraFar;
    uint gCascadeCount;
}

float sampleShadow(float3 receiver, uint cascade)
{
    const uint row = cascade * 3;
    const float4 world = float4(receiver, 1.0);
    const float3 ndc = float3(dot(gLightProjectionRows[row], world),
        dot(gLightProjectionRows[row + 1], world), dot(gLightProjectionRows[row + 2], world));
    const float2 uv = ndcToUv(ndc.xy);
    if (any(uv < 0.0) || any(uv >= 1.0) || ndc.z <= 0.0 || ndc.z >= 1.0)
        return 1.0;

    uint shadow_width, shadow_height;
    gShadowDepth.GetDimensions(shadow_width, shadow_height);
    const int2 dimensions = gCascadeCount > 1 ? int2(shadow_width, shadow_height) / 2 : int2(shadow_width, shadow_height);
    const int2 tile = int2(cascade % 2, cascade / 2) * dimensions;
    const int2 center = int2(uv * dimensions);
    const float comparison_depth = ndc.z - gDepthBiasesAndNormalBias[cascade];
    float visibility = 0.0;
    [unroll]
    for (int y = -1; y <= 1; ++y)
    {
        [unroll]
        for (int x = -1; x <= 1; ++x)
        {
            // Keep PCF taps inside this tile when using the atlas.
            const int2 pixel = center + int2(x, y);
            if (any(pixel < 0) || any(pixel >= dimensions))
                visibility += 1.0;
            else
                visibility += step(comparison_depth, gShadowDepth.Load(int3(tile + pixel, 0)));
        }
    }
    return visibility / 9.0;
}

float pixelShader(float4 position : SV_POSITION) : SV_Target
{
    const int3 pixel = int3(int2(position.xy), 0);
    const float depth = gSceneDepth.Load(pixel);
    if (depth >= 1.0)
        return 1.0;

    const float view_depth = linearizeDepth(depth, gCameraNear, gCameraFar);
    if (gCascadeCount > 1 && view_depth >= gSplitDepthsAndBlend.z)
        return 1.0;

    uint width, height;
    gSceneDepth.GetDimensions(width, height);
    const float3 world = reconstructWorldPosition(position.xy, depth, float2(width, height), gInverseViewProjection);
    const float3 normal = gWorldNormal.Load(pixel).xyz;
    const float3 receiver = world + normal * gDepthBiasesAndNormalBias.w;
    if (gCascadeCount == 1)
        return sampleShadow(receiver, 0);

    const uint cascade = view_depth < gSplitDepthsAndBlend.x ? 0 : (view_depth < gSplitDepthsAndBlend.y ? 1 : 2);
    const float near_depth = cascade == 0 ? gCameraNear : gSplitDepthsAndBlend[cascade - 1];
    const float far_depth = gSplitDepthsAndBlend[cascade];
    const float blend_start = lerp(far_depth, near_depth, gSplitDepthsAndBlend.w);
    const float visibility = sampleShadow(receiver, cascade);
    if (view_depth <= blend_start)
        return visibility;

    const float next_visibility = cascade + 1 < gCascadeCount ? sampleShadow(receiver, cascade + 1) : 1.0;
    return lerp(visibility, next_visibility, smoothstep(blend_start, far_depth, view_depth));
}
