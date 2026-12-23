#include "common/static_samplers.hlsli"

#define VA_SATURATE saturate
#define XE_GTAO_USE_HALF_FLOAT_PRECISION 0
#define XE_GTAO_FP32_DEPTHS 1
#include "xegtao/XeGTAO.hlsli"

cbuffer XeGtao : register(b0)
{
    GTAOConstants gGtao;
    float4x4 gView;
    uint gFinalDenoise;
}

#if XE_GTAO_PASS == 0

Texture2D<float> gSceneDepth : register(t0);
RWTexture2D<float> gDepthMip0 : register(u0);
RWTexture2D<float> gDepthMip1 : register(u1);
RWTexture2D<float> gDepthMip2 : register(u2);
RWTexture2D<float> gDepthMip3 : register(u3);
RWTexture2D<float> gDepthMip4 : register(u4);

[numthreads(8, 8, 1)]
void computeShader(uint2 thread : SV_DispatchThreadID, uint2 group_thread : SV_GroupThreadID)
{
    XeGTAO_PrefilterDepths16x16(thread, group_thread, gGtao, gSceneDepth, gPointClampSampler,
        gDepthMip0, gDepthMip1, gDepthMip2, gDepthMip3, gDepthMip4);
}

#elif XE_GTAO_PASS == 1

Texture2D<float> gViewDepth : register(t0);
Texture2D<float4> gWorldNormal : register(t1);
Texture2D<float> gSceneDepth : register(t2);
RWTexture2D<uint> gRawTerm : register(u0);
RWTexture2D<unorm float> gEdges : register(u1);

[numthreads(XE_GTAO_NUMTHREADS_X, XE_GTAO_NUMTHREADS_Y, 1)]
void computeShader(uint2 pixel : SV_DispatchThreadID)
{
    if (any(pixel >= uint2(gGtao.ViewportSize)))
        return;

    const int3 coord = int3(pixel, 0);
    const float3 normal = gWorldNormal.Load(coord).xyz;
    const float normal_length_squared = dot(normal, normal);
    if (gSceneDepth.Load(coord) >= 1.0 || normal_length_squared <= 0.0 || any(gGtao.ViewportSize < 16))
    {
        XeGTAO_OutputWorkingTerm(pixel, 1.0, float3(0.0, 0.0, 1.0), gRawTerm);
        gEdges[pixel] = 0.0;
        return;
    }

    const float3 view_normal = mul((float3x3)gView, normal * rsqrt(normal_length_squared));
    const uint index = HilbertIndex(pixel.x % XE_HILBERT_WIDTH, pixel.y % XE_HILBERT_WIDTH) + 288u * gGtao.NoiseIndex;
    const float2 noise = frac(0.5 + float(index) * float2(0.754877666, 0.569840291));
    static const float2 kSamples[] = { float2(1, 2), float2(2, 2), float2(3, 3), float2(9, 3) };
    const float2 samples = kSamples[XE_GTAO_QUALITY];
    XeGTAO_MainPass(pixel, samples.x, samples.y, noise, view_normal, gGtao, gViewDepth, gPointClampSampler, gRawTerm, gEdges);
}

#elif XE_GTAO_PASS == 2

Texture2D<uint> gRawTerm : register(t0);
Texture2D<float> gEdges : register(t1);
RWTexture2D<uint> gDenoisedTerm : register(u0);

[numthreads(XE_GTAO_NUMTHREADS_X, XE_GTAO_NUMTHREADS_Y, 1)]
void computeShader(uint2 thread : SV_DispatchThreadID)
{
    const uint2 pixel = thread * uint2(2, 1);
    if (any(pixel >= uint2(gGtao.ViewportSize)))
        return;

    XeGTAO_Denoise(pixel, gGtao, gRawTerm, gEdges, gPointClampSampler, gDenoisedTerm, gFinalDenoise != 0);
}

#elif XE_GTAO_PASS == 3 || XE_GTAO_PASS == 4

Texture2D<uint> gRawTerm : register(t0);
#if XE_GTAO_PASS == 4
Texture2D<float4> gNrdVisibility : register(t1);
Texture2D<float4> gWorldNormal : register(t3);
#else
Texture2D<uint> gDenoisedTerm : register(t1);
#endif
Texture2D<float> gSceneDepth : register(t2);
RWTexture2D<float> gRawVisibility : register(u0);
RWTexture2D<float> gFilteredVisibility : register(u1);

[numthreads(XE_GTAO_NUMTHREADS_X, XE_GTAO_NUMTHREADS_Y, 1)]
void computeShader(uint2 pixel : SV_DispatchThreadID)
{
    if (any(pixel >= uint2(gGtao.ViewportSize)))
        return;

    const int3 coord = int3(pixel, 0);
    const bool sky = gSceneDepth.Load(coord) >= 1.0;
    const float raw_visibility = sky ? 1.0 : saturate(gRawTerm.Load(coord) * (XE_GTAO_OCCLUSION_TERM_SCALE / 255.0));
    gRawVisibility[pixel] = raw_visibility;
#if XE_GTAO_PASS == 4
    const float3 normal = gWorldNormal.Load(coord).xyz;
    const bool valid = !sky && dot(normal, normal) > 1e-6;
    gFilteredVisibility[pixel] = valid ? saturate(gNrdVisibility.Load(coord).r) : raw_visibility;
#else
    if (gFinalDenoise != 0)
        gFilteredVisibility[pixel] = sky ? 1.0 : (float)gDenoisedTerm.Load(coord) / 255.0;
#endif
}

#endif
