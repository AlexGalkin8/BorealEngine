#include "gi/software_gi_common.hlsli"

Texture2D<float> gDepth : register(t0);
StructuredBuffer<SoftwareGiProbe> gProbes : register(t1);

cbuffer SoftwareGiProbeView : register(b0)
{
    float4x4 gViewProjection;
    float3 gGridOrigin;
    float gMarkerSize;
    float3 gGridStep;
    float gInvWidth;
    float gInvHeight;
}

struct ProbeMarker
{
    float4 position : SV_POSITION;
    float2 offset : TEXCOORD0;
    nointerpolation float3 irradiance : COLOR0;
    nointerpolation uint rejected : TEXCOORD1;
};

ProbeMarker vertexShader(uint vertex : SV_VertexID, uint instance : SV_InstanceID)
{
    const float2 corners[] = {
        float2(-1.0, -1.0), float2(-1.0, 1.0), float2(1.0, -1.0),
        float2(1.0, -1.0), float2(-1.0, 1.0), float2(1.0, 1.0)
    };
    const float2 corner = corners[vertex];
    const float3 center = gGridOrigin + gGridStep * getSoftwareGiProbeCell(instance);
    float4 clip_position = mul(gViewProjection, float4(center, 1.0));
    clip_position.xy += corner * (clip_position.w * gMarkerSize) * float2(gInvWidth, gInvHeight);

    const SoftwareGiProbe probe = gProbes[instance];
    float3 irradiance = 0.0;
    [unroll]
    for (uint lobe = 0; lobe < 6; ++lobe)
    {
        irradiance += probe.irradiance[lobe].rgb;
    }
    ProbeMarker output;
    output.position = clip_position;
    output.offset = corner;
    output.irradiance = irradiance / 6.0;
    output.rejected = probe.irradiance[0].a == 0.0 ? 1 : 0;
    return output;
}

float4 pixelShader(ProbeMarker input) : SV_Target
{
    if (input.rejected != 0)
    {
        // Rejected probes may be inside geometry, so draw their crosses through occluders.
        const float diagonal_distance = abs(abs(input.offset.x) - abs(input.offset.y));
        clip(0.20 - diagonal_distance);
        return float4(2.0, 0.015, 0.015, 1.0);
    }

    const float radius_squared = dot(input.offset, input.offset);
    clip(1.0 - radius_squared);
    const float depth = gDepth.Load(int3(int2(input.position.xy), 0));
    clip(depth + 1e-4 - input.position.z);
    const float3 color = radius_squared < 0.61 ? max(input.irradiance, 0.0) * 4.0 : float3(0.9, 0.9, 0.9);
    return float4(color, 1.0);
}
