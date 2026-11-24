#include "environment_sampling.hlsli"
#include "space_transform.hlsli"

Texture2D<float4> gEnvironment : register(t0);

cbuffer Sky : register(b0)
{
    float4x4 gInverseViewProjection;
}

struct SkyVertex
{
    float4 position : SV_POSITION;
    float3 world_ray : TEXCOORD0;
};

SkyVertex vertexShader(uint vertex_id : SV_VertexID)
{
    const float2 uv = float2((vertex_id << 1) & 2, vertex_id & 2);
    const float2 ndc = uvToNdc(uv);

    SkyVertex output;
    // Matching the depth clear value leaves all opaque geometry untouched.
    output.position = float4(ndc, 1.0, 1.0);
    output.world_ray = mul(gInverseViewProjection, output.position).xyz;
    return output;
}

float4 pixelShader(SkyVertex input) : SV_Target
{
    return float4(sampleEquirectangular(gEnvironment, normalize(input.world_ray)), 0.0);
}
