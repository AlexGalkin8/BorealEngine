#ifndef BOREAL_GBUFFER_COMMON_HLSLI
#define BOREAL_GBUFFER_COMMON_HLSLI

#include "geometry/mesh_material.hlsli"

#ifdef BOREAL_GPU_GBUFFER
struct GBufferDraw
{
    MeshMaterial material;
    uint first_visible_instance;
    uint base_color_texture;
    uint normal_texture;
    uint material_texture;
    uint emissive_texture;
    uint occlusion_texture;
};

StructuredBuffer<GBufferDraw> gGBufferDraws : register(t7);
Texture2D<float4> gGBufferTextures[] : register(t8);
#else
Texture2D<float4> gNormalTexture : register(t1);
Texture2D<float4> gMaterialTexture : register(t2);
Texture2D<float4> gEmissiveTexture : register(t3);
Texture2D<float4> gOcclusionTexture : register(t4);
#endif

#include "geometry/mesh_transform.hlsli"
#include "geometry/mesh_motion.hlsli"
#include "geometry/gbuffer.hlsli"
#include "common/shader_constants.hlsli"

// Match render::EMaterialTextureType.
static const uint kMetallicRoughnessTexture = 1;
static const uint kSpecularGlossinessTexture = 2;

struct VS_INPUT
{
    float3 position : POSITION;
    float2 texcoord : TEXCOORD0;
    float4 color : COLOR0;
    float3 normal : NORMAL0;
    float4 tangent : TANGENT0;
    float2 normal_texcoord : TEXCOORD1;
    float2 metallic_roughness_texcoord : TEXCOORD2;
    float2 emissive_texcoord : TEXCOORD3;
    float2 occlusion_texcoord : TEXCOORD4;
};

struct VS_OUTPUT
{
    float4 position : SV_POSITION;
    float2 texcoord : TEXCOORD0;
    float3 world_position : TEXCOORD1;
    float2 normal_texcoord : TEXCOORD2;
    float3 world_normal : TEXCOORD3;
    float4 world_tangent : TEXCOORD4;
    float2 metallic_roughness_texcoord : TEXCOORD5;
    float4 current_clip_position : TEXCOORD6;
    float4 previous_clip_position : TEXCOORD7;
    float2 emissive_texcoord : TEXCOORD8;
    float2 occlusion_texcoord : TEXCOORD9;
    float4 tangent_plane : TEXCOORD10;
    float4 color : COLOR0;
};

VS_OUTPUT transformGBufferVertex(VS_INPUT input, uint instance_id : SV_InstanceID)
{
    VS_OUTPUT output;
    const MeshVertexTransform transform = loadMeshVertexTransform(instance_id);
    const float4x4 world = transform.world;
    const float4 world_position = transformMeshPositionToWorldSpace(input.position, transform);
    output.position = projectMeshWorldPosition(world_position);
    output.previous_clip_position = getPreviousMeshClipPosition(input.position, world_position, output.position, transform);
    output.texcoord = input.texcoord;
    output.world_position = world_position.xyz;
    output.current_clip_position = output.position;
    output.normal_texcoord = input.normal_texcoord;
    output.metallic_roughness_texcoord = input.metallic_roughness_texcoord;
    output.emissive_texcoord = input.emissive_texcoord;
    output.occlusion_texcoord = input.occlusion_texcoord;
    float world_sign;
    output.world_normal = transformMeshNormalToWorldSpace(input.normal, (float3x3)world, world_sign);
    output.world_tangent = float4(mul((float3x3)world, input.tangent.xyz), input.tangent.w * world_sign);
#ifdef BOREAL_FOLIAGE
    output.world_normal = rotateFoliageVector(output.world_normal, transform.foliage);
    output.world_tangent.xyz = rotateFoliageVector(output.world_tangent.xyz, transform.foliage);
    output.tangent_plane = 0.0;
#else
    const float3 relative_position = mul((float3x3)world, input.position);
    output.tangent_plane = float4(relative_position, dot(relative_position, output.world_normal));
#endif
    output.color = input.color;
    return output;
}

float calculateSpecularRoughness(float perceptual_roughness, float3 world_normal)
{
    const float3 normal_dx = ddx_fine(world_normal);
    const float3 normal_dy = ddy_fine(world_normal);
    const float normal_variance = dot(normal_dx, normal_dx) + dot(normal_dy, normal_dy);

    // Broaden GGX where the shading normal changes across a pixel. GGX alpha is roughness squared.
    const float kSpecularVarianceScale = 0.25;
    const float kMaxSpecularKernelVariance = 0.04;
    const float alpha = perceptual_roughness * perceptual_roughness;
    const float kernel_variance = min(normal_variance * kSpecularVarianceScale, kMaxSpecularKernelVariance);
    return sqrt(sqrt(saturate(alpha * alpha + kernel_variance)));
}

#endif // BOREAL_GBUFFER_COMMON_HLSLI
