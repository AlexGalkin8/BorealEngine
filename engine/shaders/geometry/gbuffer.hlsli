#ifndef BOREAL_GBUFFER_HLSLI
#define BOREAL_GBUFFER_HLSLI

#include "common/normal_encoding.hlsli"

// Shared mesh and terrain MRT layout. Keep the target order in sync with FrameResources.
// Base alpha marks coverage. Normal W stores filtered roughness, material RG the asset
// roughness and metallic. Geometric XY stores the octahedral normal and Z the surface offset.
// Specular alpha selects explicit F0. Negative emissive alpha denotes an unlit surface.
struct GBufferData
{
    float4 base_color : SV_Target0;
    float4 world_normal : SV_Target1;
    float2 material : SV_Target2;
    float2 motion : SV_Target3;
    float4 geometric_normal : SV_Target4;
    float4 emissive : SV_Target5;
    float4 specular : SV_Target6;
};

static const float kGBufferUnlit = -1.0;

bool isGBufferUnlit(float occlusion)
{
    return occlusion < 0.0;
}

GBufferData encodeGBuffer(float3 albedo, float3 world_normal, float filtered_roughness, float2 material, float2 motion,
    float2 encoded_face_normal, float surface_offset, float3 emissive, float occlusion, float4 specular)
{
    GBufferData output;
    output.base_color = float4(albedo, 1.0);
    output.world_normal = float4(world_normal, filtered_roughness);
    output.material = material;
    output.motion = motion;
    output.geometric_normal = float4(encoded_face_normal, surface_offset, 0.0);
    output.emissive = float4(emissive, occlusion);
    output.specular = specular;
    return output;
}

#endif // BOREAL_GBUFFER_HLSLI
