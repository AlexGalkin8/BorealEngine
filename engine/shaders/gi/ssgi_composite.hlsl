#include "fullscreen_triangle.hlsli"
#include "shader_constants.hlsli"

Texture2D<float4> gIndirectLighting : register(t0);
#ifdef SSGI_RSM_HYBRID
Texture2D<float4> gPointRsmLighting : register(t1);
Texture2D<float4> gSsgiConfidence : register(t2);
Texture2D<float4> gRsmCoveredLighting : register(t3);
Texture2D<float4> gRsmSourceLighting : register(t4);

static const float kMinLuminance = 1e-6;
static const float kUnattenuatedRsmFraction = 0.2;
static const float kRsmExcessReduction = 0.7;

cbuffer HybridConstants : register(b0)
{
    float gConfidenceOffset;
}

float getLuminance(float3 color)
{
    return dot(max(color, 0.0), kLinearRec709LuminanceWeights);
}
#endif

float4 pixelShader(float4 position : SV_POSITION) : SV_Target
{
    const int3 pixel = int3(int2(position.xy), 0);
    const float3 indirect_lighting = gIndirectLighting.Load(pixel).rgb;
#ifdef SSGI_RSM_HYBRID
    const float confidence = saturate(gSsgiConfidence.Load(pixel).a - gConfidenceOffset);
    const float3 rsm = gPointRsmLighting.Load(pixel).rgb;
    const float3 covered_ssgi = gRsmCoveredLighting.Load(pixel).rgb;
    const float rsm_luminance = getLuminance(rsm);
    const float ssgi_luminance = getLuminance(covered_ssgi);
    const float unshadowed_direct = gRsmSourceLighting.Load(pixel).a;

    // A ray can hit a dark surface even where RSM finds light from outside the screen-space trace.
    const float ssgi_share = ssgi_luminance / max(ssgi_luminance + rsm_luminance, kMinLuminance);
    const float ssgi_weight = confidence * ssgi_share;
    // Reduce excess bounce relative to the unshadowed light. Using shadowed direct light would imprint its edges on diffuse GI.
    const float rsm_excess = clamp(rsm_luminance - kUnattenuatedRsmFraction * unshadowed_direct, 0.0, unshadowed_direct);
    const float excess_weight = kRsmExcessReduction * rsm_excess / max(rsm_luminance, kMinLuminance);
    const float lit_receiver_weight = excess_weight * saturate(1.0 - 2.0 * ssgi_share);
    // Only replace contributions from lights present in both estimates.
    const float3 covered_lighting = lerp(rsm, covered_ssgi, max(ssgi_weight, lit_receiver_weight));
    return float4(indirect_lighting + covered_lighting, 0.0);
#else
    return float4(indirect_lighting, 0.0);
#endif
}
