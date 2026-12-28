#include "shared/postprocess.hlsli"
#include "common/fullscreen_triangle.hlsli"
#include "common/color.hlsli"
#include "debug/debug_visualization.hlsli"
#include "postprocess/antialiasing/taa_history.hlsli"
#include "common/static_samplers.hlsli"

Texture2D<float4> gSceneLighting : register(t0);
Texture2D<float4> gAlbedo : register(t1);
Texture2D<float4> gWorldNormal : register(t2);
Texture2D<float2> gMaterial : register(t3);
Texture2D<float> gAmbientOcclusion : register(t4);
Texture2D<float> gShadowMap : register(t5);
Texture2D<float2> gMotionVectors : register(t6);
Texture2D<float4> gAutoExposure : register(t7);
Texture2D<float4> gReflectionHits : register(t8);

ConstantBuffer<ToneMappingConstants> gPost : register(b0);

float4 pixelShader(float4 position : SV_POSITION) : SV_Target
{
    const int3 coordinates = int3(int2(position.xy), 0);
    if (gPost.taa_debug_view != ETaaDebugView::kOff)
    {
        return float4(visualizeTaaHistory(gSceneLighting.Load(coordinates).a, gPost.taa_debug_view), 1.0);
    }
    const EDebugRenderView view = gPost.debug_view;
    // Debug sources reuse the HDR and shadow slots. See debugSource and ToneMappingPass.
    if (view == EDebugRenderView::kDepth)
    {
        return visualizeDepth(gShadowMap.Load(coordinates), gPost.near_plane, gPost.far_plane);
    }
    if (view == EDebugRenderView::kGeometricNormal)
    {
        const float3 normal = decodeOctahedralNormal(gSceneLighting.Load(coordinates).xy);
        return visualizeNormal(normal, gAlbedo.Load(coordinates).a);
    }
    if (view == EDebugRenderView::kMaterialOcclusion || view == EDebugRenderView::kFilteredRoughness)
    {
        const float value = view == EDebugRenderView::kMaterialOcclusion ? gSceneLighting.Load(coordinates).a : gWorldNormal.Load(coordinates).a;
        return float4((saturate(value) * gAlbedo.Load(coordinates).a).xxx, 1.0);
    }
    // Raw SSGI, emissive, raw software GI and both sky textures use the same
    // linear display as the resource strip. Lighting HDR also serves Final without tone mapping.
    if (view == EDebugRenderView::kSsgiRaw || view == EDebugRenderView::kEmissive || view == EDebugRenderView::kSoftwareGiRaw ||
        view == EDebugRenderView::kDiffuseSkyRaw || view == EDebugRenderView::kDiffuseSkyHdr)
    {
        return float4(saturate(gSceneLighting.Load(coordinates).rgb), 1.0);
    }
    if (view == EDebugRenderView::kMaterialSpecular)
    {
        return float4(saturate(gSceneLighting.Load(coordinates).rgb) * gAlbedo.Load(coordinates).a, 1.0);
    }
    if (view == EDebugRenderView::kAlbedo)
    {
        return float4(saturate(gAlbedo.Load(coordinates).rgb), 1.0);
    }
    if (view == EDebugRenderView::kWorldNormal)
    {
        const float coverage = gAlbedo.Load(coordinates).a;
        const float3 normal = gWorldNormal.Load(coordinates).xyz;
        return visualizeNormal(normal, coverage);
    }

    if (view == EDebugRenderView::kRoughness || view == EDebugRenderView::kMetallic)
    {
        const float2 material = gMaterial.Load(coordinates);
        const float value = view == EDebugRenderView::kRoughness ? material.r : material.g;
        return float4(value.xxx, 1.0);
    }

    if (view == EDebugRenderView::kAmbientOcclusion)
    {
        uint width, height;
        gSceneLighting.GetDimensions(width, height);
        const float2 uv = position.xy / float2(width, height);
        const float visibility = gAmbientOcclusion.SampleLevel(gPointClampSampler, uv, 0.0);
        return float4(visibility.xxx, 1.0);
    }

    if (view == EDebugRenderView::kShadowMap)
    {
        uint width, height, shadow_width, shadow_height;
        gSceneLighting.GetDimensions(width, height);
        gShadowMap.GetDimensions(shadow_width, shadow_height);
        const float2 uv = position.xy / float2(width, height);
        const float depth = gShadowMap.Load(int3(int2(uv * float2(shadow_width, shadow_height)), 0));
        return float4(depth.xxx, 1.0);
    }

    if (view == EDebugRenderView::kShadowVisibility)
    {
        uint width, height;
        gSceneLighting.GetDimensions(width, height);
        const float2 uv = position.xy / float2(width, height);
        const float visibility = gShadowMap.SampleLevel(gPointClampSampler, uv, 0.0);
        return float4(visibility.xxx * gAlbedo.Load(coordinates).a, 1.0);
    }

    if (view == EDebugRenderView::kMotionVectors)
    {
        const float coverage = gAlbedo.Load(coordinates).a;
        return visualizeMotion(gMotionVectors.Load(coordinates), coverage);
    }

    if (view == EDebugRenderView::kScreenSpaceReflectionHits)
    {
        const float4 hit = gReflectionHits.Load(coordinates);
        return float4(float3(hit.xy, 1.0) * saturate(hit.a), 1.0);
    }

    float3 color;
    if (view == EDebugRenderView::kScreenSpaceReflectionColor)
    {
        const float4 hit = gReflectionHits.Load(coordinates);
        if (hit.a <= 0.0)
            return float4(0.0, 0.0, 0.0, 1.0);
        color = gSceneLighting.SampleLevel(gLinearClampSampler, hit.xy, 0.0).rgb;
    }
    else
    {
        color = gSceneLighting.Load(coordinates).rgb;
    }

    const float3 hdr = max(color, 0.0);
    const float adapted_ev = gPost.auto_exposure_enabled != 0 ? gAutoExposure.Load(int3(0, 0, 0)).x : 0.0;
    const float3 exposed = hdr * (gPost.exposure * exp2(adapted_ev));
    const float3 linear_color = view == EDebugRenderView::kLightingHDR ? saturate(hdr) : exposed / (1.0 + exposed);
    return float4(encodeSrgb(linear_color), 1.0);
}
