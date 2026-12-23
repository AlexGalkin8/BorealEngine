#include "lighting/environment_sampling.hlsli"
#include "common/space_transform.hlsli"

Texture2D<float4> gEnvironment : register(t0);

cbuffer Sky : register(b0)
{
    float4x4 gInverseViewProjection;
    float3 gSunDirection;
    float gSunIntensity;
    float3 gSunColor;
}

static const float kSunDiskEdgeCosine = 0.99996;
static const float kSunDiskCenterCosine = 0.99999;
static const float kSunHaloFalloff = 625.0;
static const float kSunDiskGain = 4.0;
static const float kSunHaloGain = 0.18;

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
    const float3 direction = normalize(input.world_ray);
    float3 radiance = sampleEquirectangular(gEnvironment, direction);
    if (gSunIntensity > 0.0)
    {
        const float cosine = dot(direction, gSunDirection);
        const float disk = smoothstep(kSunDiskEdgeCosine, kSunDiskCenterCosine, cosine);
        const float halo = exp2(kSunHaloFalloff * (min(cosine, 1.0) - 1.0));
        radiance += max(gSunColor, 0.0) * (gSunIntensity * (kSunDiskGain * disk + kSunHaloGain * halo));
    }
    return float4(radiance, 0.0);
}
