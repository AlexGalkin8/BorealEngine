#include "space_transform.hlsli"
#ifdef NRD_SKY_INPUT
#include "normal_encoding.hlsli"
#endif
#include "gi/point_rsm_coordinates.hlsli"
#ifdef NRD_XEGTAO_INPUT
#include "xegtao/XeGTAOTypes.hlsli"
#endif

Texture2D<float> gDepth : register(t0);
Texture2D<float4> gNormal : register(t1);
#ifdef NRD_SKY_INPUT
Texture2D<float2> gGeometricNormal : register(t2);
#else
Texture2D<float2> gMaterial : register(t2);
#endif
Texture2D<float2> gMotion : register(t3);
#if defined(NRD_XEGTAO_INPUT)
Texture2D<uint> gWorkingVisibility : register(t4);
#elif defined(NRD_RSM_INPUT) || defined(NRD_SKY_INPUT)
Texture2D<float4> gRadiance : register(t4);
#else
StructuredBuffer<float4> gRadiance : register(t4);
#endif
#ifdef NRD_SPECULAR_INPUT
#include "gi/specular_denoising.hlsli"
Texture2D<float4> gSpecularResponse : register(t5);
#endif
RWTexture2D<float4> gNrdRadiance : register(u0);
RWTexture2D<float4> gNrdNormalRoughness : register(u1);
RWTexture2D<float2> gNrdMotion : register(u2);
RWTexture2D<float> gNrdViewZ : register(u3);
#if !defined(NRD_RSM_INPUT) && !defined(NRD_XEGTAO_INPUT) && !defined(NRD_SKY_INPUT)
RWTexture2D<float4> gResolveSurface : register(u4);
RWTexture2D<float> gConfidence : register(u5);
#endif

cbuffer NrdDenoiserInput : register(b0)
{
    uint2 gTraceSize;
    uint gSampleCount;
    float gNear;
    float gFar;
    uint gReblur;
    uint gGatherDivisor;
    uint gSpecularAntiAliasing;
    float4x4 gInverseViewProjection;
    float4 gOldLight;
    float4 gNewLight;
    float gEditStrength;
}

float4 packNrdNormalRoughness(float3 normal, float roughness)
{
    // NRD's RGB10A2 encoding stores projected XY, signed roughness, and a two-bit material ID.
    const float3 octahedral = normal / dot(abs(normal), 1.0);
    const float signed_roughness = (normal.z < 0.0 ? -1.0 : 1.0) * max(roughness, 3.0 / 1024.0);
    const float3 packed = float3(octahedral.y + octahedral.x, octahedral.y - octahedral.x, signed_roughness);
    return float4(packed * 0.5 + 0.5, 0.0);
}

[numthreads(8, 8, 1)]
void computeShader(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= gTraceSize))
    {
        return;
    }

    uint width, height;
    gDepth.GetDimensions(width, height);
#if defined(NRD_XEGTAO_INPUT)
    const uint2 receiver = id.xy;
    const float visibility = gWorkingVisibility.Load(int3(receiver, 0)) * (XE_GTAO_OCCLUSION_TERM_SCALE / 255.0);
    // Diffuse RELAX uses the RGB signal. The AO instance disables distance reconstruction and pre-blur.
    const float4 signal = float4(visibility.xxx, 1.0);
    const float roughness = 1.0;
#elif defined(NRD_SKY_INPUT)
    const uint2 receiver = getTraceReceiverPixel(id.xy, gTraceSize, uint2(width, height));
    // The sky signal has no representative surface hit distance.
    const float4 signal = float4(gRadiance.Load(int3(id.xy, 0)).rgb, 1.0);
    const float roughness = 1.0;
#elif defined(NRD_RSM_INPUT)
    // Match the receiver used by Point RSM Gather for each low-resolution pixel.
    const uint2 receiver = getRsmReceiverPixel(id.xy, gTraceSize, uint2(width, height), gGatherDivisor);
    const float4 signal = gRadiance.Load(int3(id.xy, 0));
#else
    const uint2 receiver = getTraceReceiverPixel(id.xy, gTraceSize, uint2(width, height));
    const float4 signal = gRadiance[id.y * gTraceSize.x + id.x] / float(gSampleCount);
#endif
    const int3 pixel = int3(receiver, 0);
#if !defined(NRD_XEGTAO_INPUT) && !defined(NRD_SKY_INPUT)
    float roughness = gMaterial.Load(pixel).x;
#endif
    const float depth = gDepth.Load(pixel);
    const float4 normal_data = gNormal.Load(pixel);
    const float3 n = normal_data.xyz;
    const bool valid = depth < 1.0 && dot(n, n) > 1e-6;
    const float view_z = valid ? linearizeDepth(depth, gNear, gFar) : 2.0 * gFar;
#ifdef NRD_SKY_INPUT
    const float3 normal = valid ? decodeOctahedralNormal(gGeometricNormal.Load(pixel)) : float3(0.0, 0.0, 1.0);
#else
    const float3 normal = valid ? normalize(n) : float3(0.0, 0.0, 1.0);
#endif
    float3 radiance = signal.rgb;
    float hit_distance = min(signal.w, 65504.0);
#ifdef NRD_SPECULAR_INPUT
    roughness = max(kMinPbrRoughness, max(roughness, gSpecularAntiAliasing != 0 ? normal_data.w : 0.0));
    hit_distance = normalizeReblurSpecularHitDistance(hit_distance, view_z, roughness);
    radiance /= getSpecularDenoiserModulation(gSpecularResponse.Load(pixel).rgb);
#endif
    const float3 rgb = clamp(radiance, 0.0, 65504.0);
    // RELAX consumes linear RGB and distance in scene units. REBLUR expects YCoCg and normalized distance.
    float3 packed_radiance = rgb;
    if (gReblur != 0)
    {
        const float luma = dot(rgb, float3(0.25, 0.5, 0.25));
        packed_radiance = float3(luma, (rgb.r - rgb.b) * 0.5, rgb.g - luma);
    }
    gNrdRadiance[id.xy] = valid ? float4(packed_radiance, hit_distance) : 0.0;
    gNrdNormalRoughness[id.xy] = packNrdNormalRoughness(normal, roughness);
    gNrdMotion[id.xy] = valid ? gMotion.Load(pixel) : 0.0;
    gNrdViewZ[id.xy] = view_z;
#if !defined(NRD_RSM_INPUT) && !defined(NRD_XEGTAO_INPUT) && !defined(NRD_SKY_INPUT)
    if (gEditStrength > 0.0)
    {
        const float3 p = reconstructWorldPosition(float2(receiver) + 0.5, depth, float2(width, height), gInverseViewProjection);
        const float old_distance = distance(p, gOldLight.xyz) / max(gOldLight.w, 1e-5);
        const float new_distance = distance(p, gNewLight.xyz) / max(gNewLight.w, 1e-5);
        const float influence = 1.0 - smoothstep(0.7, 1.4, min(old_distance, new_distance));
        gConfidence[id.xy] = valid ? 1.0 - gEditStrength * influence : 1.0;
    }
    gResolveSurface[id.xy] = valid ? float4(normal, view_z) : 0.0;
#endif
}
