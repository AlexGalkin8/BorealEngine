#include "fullscreen_triangle.hlsli"
#include "space_transform.hlsli"
#include "gi/ssgi_material.hlsli"
#include "gi/software_gi_common.hlsli"

Texture2D<float> gDepth : register(t0);
Texture2D<float4> gNormal : register(t1);
Texture2D<float4> gBaseColor : register(t2);
Texture2D<float2> gMaterial : register(t3);
Texture2D<float4> gEmissive : register(t4);
Texture2D<float4> gSpecular : register(t5);
StructuredBuffer<SoftwareGiProbe> gProbes : register(t6);

cbuffer SoftwareGiResolve : register(b0)
{
    float4x4 gInverseViewProjection;
    float3 gGridOrigin;
    uint gShowProbes;
    float3 gGridStep;
}

float3 evaluateProbe(uint index, float3 normal, float3 to_surface, out float weight)
{
    const SoftwareGiProbe probe = gProbes[index];
    const float distance = length(to_surface);
    const float3 direction = to_surface / max(distance, 1e-4);
    const uint3 normal_lobes = getSoftwareGiLobes(normal);
    const float3 normal_weights = softwareGiDominantDirectionWeights(normal);
    const uint3 distance_lobes = getSoftwareGiLobes(direction);
    const float3 distance_weights = softwareGiDominantDirectionWeights(direction);
    const float2 moments = probe.distance_moments[distance_lobes.x] * distance_weights.x +
        probe.distance_moments[distance_lobes.y] * distance_weights.y + probe.distance_moments[distance_lobes.z] * distance_weights.z;
    const float variance = max(moments.y - moments.x * moments.x, 1e-4);
    const float delta = max(distance - moments.x, 0.0);
    const float visibility = variance / (variance + delta * delta);
    const float facing = saturate(0.5 - 0.5 * dot(normal, direction));
    weight = probe.irradiance[0].a * max(facing * facing, 0.02) * visibility * visibility * visibility;
    return probe.irradiance[normal_lobes.x].rgb * normal_weights.x +
        probe.irradiance[normal_lobes.y].rgb * normal_weights.y + probe.irradiance[normal_lobes.z].rgb * normal_weights.z;
}

float4 pixelShader(float4 position : SV_POSITION) : SV_Target
{
    const int3 pixel = int3(int2(position.xy), 0);
    const float depth = gDepth.Load(pixel);
    const float4 albedo = gBaseColor.Load(pixel);
    const float occlusion = gEmissive.Load(pixel).a;
    const float3 normal = gNormal.Load(pixel).xyz;
    if (depth >= 1.0 || albedo.a == 0.0 || occlusion < 0.0 || dot(normal, normal) < 1e-6)
    {
        return 0.0;
    }

    uint width, height;
    gDepth.GetDimensions(width, height);
    const float3 world = reconstructWorldPosition(position.xy, depth, float2(width, height), gInverseViewProjection);
    const float3 n = normalize(normal);
    // Bias the lookup toward the receiving side of the surface.
    const float3 biased_position = world + n * (0.1 * min(gGridStep.x, min(gGridStep.y, gGridStep.z)));
    const float3 cell_position = clamp((biased_position - gGridOrigin) / gGridStep, 0.0, float(kSoftwareGiGridSize - 1));
    const uint3 base_cell = min(uint3(cell_position), kSoftwareGiGridSize - 2);
    const float3 fraction = cell_position - base_cell;
    float3 irradiance = 0.0;
    float weight_sum = 0.0;
    [unroll]
    for (uint corner = 0; corner < 8; ++corner)
    {
        const uint3 offset = uint3(corner & 1, (corner >> 1) & 1, corner >> 2);
        const uint3 cell = base_cell + offset;
        const float3 weights = lerp(1.0 - fraction, fraction, float3(offset));
        float probe_weight;
        const float3 center = gGridOrigin + gGridStep * cell;
        const float3 probe = evaluateProbe(getSoftwareGiProbeIndex(cell), n, biased_position - center, probe_weight);
        const float weight = probe_weight * weights.x * weights.y * weights.z;
        irradiance += weight * probe;
        weight_sum += weight;
    }

    const float3 reflectance = calculateSsgiDiffuseReflectance(albedo.rgb, gMaterial.Load(pixel).y, gSpecular.Load(pixel), occlusion);
    const float3 indirect = irradiance * reflectance / max(weight_sum, 1e-4);
    const float background = dot(indirect, kLinearRec709LuminanceWeights) * 0.25;
    return float4(gShowProbes != 0 ? background.xxx : indirect, 0.0);
}
