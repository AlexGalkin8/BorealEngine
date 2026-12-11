#include "diffuse_lighting.hlsli"
#include "directional_shadow_sampling.hlsli"
#include "environment_sampling.hlsli"
#include "mesh_material.hlsli"
#include "mesh_transform.hlsli"

#ifndef BOREAL_GPU_TRANSLUCENCY
Texture2D<float4> gEmissiveTexture : register(t1);
Texture2D<float4> gOcclusionTexture : register(t3);
#else
struct ForwardMaterial
{
    float4 base_color_factor;
    float3 emissive_factor;
    float occlusion_strength;
    uint flags;
    uint first_texture;
    uint double_sided;
};
StructuredBuffer<ForwardMaterial> gForwardMaterials : register(t6);
Texture2D<float4> gForwardTextures[] : register(t8);
#endif
Texture2D<float4> gDiffuseIrradiance : register(t2);
Texture2D<float> gShadowDepth : register(t4);

cbuffer ForwardLighting : register(b2)
{
    float3 gDirectionToLight;
    float gDiffuseIblIntensity;
    float3 gLightGain;
    uint gHasDirectionalShadows;
    DirectionalShadowSamplingConstants gDirectionalShadow;
}

struct VertexOutput
{
    float4 position : SV_POSITION;
    float2 texcoord : TEXCOORD0;
    float3 world_normal : TEXCOORD1;
    float3 world_position : TEXCOORD2;
    float2 emissive_texcoord : TEXCOORD3;
    float2 occlusion_texcoord : TEXCOORD4;
    float4 color : COLOR0;
#ifdef BOREAL_GPU_TRANSLUCENCY
    nointerpolation float world_sign : TEXCOORD5;
#endif
};

VertexOutput vertexShader(float3 position : POSITION, float2 texcoord : TEXCOORD0, float4 color : COLOR0,
    float3 normal : NORMAL0, float2 emissive_texcoord : TEXCOORD3, float2 occlusion_texcoord : TEXCOORD4)
{
    VertexOutput output;
#ifdef BOREAL_GPU_TRANSLUCENCY
    const float4x4 world = getTranslucentWorldMatrix();
#else
    const float4x4 world = gWorld;
#endif
    const float4 world_position = mul(world, float4(position, 1.0));
    output.position = projectMeshWorldPosition(world_position);
    output.texcoord = texcoord;
    output.emissive_texcoord = emissive_texcoord;
    output.occlusion_texcoord = occlusion_texcoord;
    output.color = color;
    output.world_position = world_position.xyz;
    const float3 axis_x = mul((float3x3)world, float3(1.0, 0.0, 0.0));
    const float3 axis_y = mul((float3x3)world, float3(0.0, 1.0, 0.0));
    const float3 axis_z = mul((float3x3)world, float3(0.0, 0.0, 1.0));
    const float3 cofactor_x = cross(axis_y, axis_z);
    const float world_sign = sign(dot(axis_x, cofactor_x));
    output.world_normal = world_sign * (normal.x * cofactor_x + normal.y * cross(axis_z, axis_x) + normal.z * cross(axis_x, axis_y));
#ifdef BOREAL_GPU_TRANSLUCENCY
    output.world_sign = world_sign;
#endif
    return output;
}

float4 pixelShader(VertexOutput input, bool front_face : SV_IsFrontFace) : SV_Target
{
    const float3 face_normal = cross(ddx(input.world_position), ddy(input.world_position));
#ifdef BOREAL_GPU_TRANSLUCENCY
    const ForwardMaterial material = gForwardMaterials[gForwardDrawIndex];
    front_face = front_face != (input.world_sign < 0.0);
    if (material.double_sided == 0 && !front_face)
    {
        discard;
    }
    const uint texture_start = material.first_texture;
    const float4 base_color = sampleBaseColor(gForwardTextures[NonUniformResourceIndex(texture_start)], input.texcoord, material.flags)
        * material.base_color_factor * input.color;
    const float3 emissive_factor = material.emissive_factor;
    const bool unlit = isUnlitMaterial(material.flags);
#else
    const float4 base_color = sampleBaseColor(input.texcoord) * gBaseColorFactor * input.color;
    const float3 emissive_factor = gEmissiveFactor;
    const bool unlit = isUnlitMaterial();
#endif
    if (unlit)
    {
        return float4(base_color.rgb, saturate(base_color.a));
    }
    const bool has_normal = dot(input.world_normal, input.world_normal) > 0.0;
    const float3 normal = has_normal ? normalize(input.world_normal) * (front_face ? 1.0 : -1.0)
        : face_normal * rsqrt(max(dot(face_normal, face_normal), kMinGeometricNormalLengthSquared));

    float visibility = 1.0;
    if (gHasDirectionalShadows != 0)
    {
        // Select the cascade using the transparent fragment's own depth.
        const float view_depth = linearizeDepth(input.position.z, gDirectionalShadow.camera_near, gDirectionalShadow.camera_far);
        visibility = evaluateDirectionalShadow(gShadowDepth, gDirectionalShadow, input.world_position, normal, view_depth);
    }
    float3 lighting = visibility * gLightGain * calculateDiffuseLighting(base_color.rgb, saturate(dot(normal, gDirectionToLight)));
    if (gDiffuseIblIntensity > 0.0)
    {
#ifdef BOREAL_GPU_TRANSLUCENCY
        const float occlusion = sampleMaterialOcclusion(gForwardTextures[NonUniformResourceIndex(texture_start + 2)],
            input.occlusion_texcoord, material.occlusion_strength);
#else
        const float occlusion = sampleMaterialOcclusion(gOcclusionTexture, input.occlusion_texcoord);
#endif
        lighting += gDiffuseIblIntensity * occlusion * base_color.rgb * sampleEquirectangular(gDiffuseIrradiance, normal);
    }
    if (any(emissive_factor > 0.0))
    {
#ifdef BOREAL_GPU_TRANSLUCENCY
        lighting += gForwardTextures[NonUniformResourceIndex(texture_start + 1)].Sample(gLinearWrapSampler, input.emissive_texcoord).rgb
            * emissive_factor;
#else
        lighting += gEmissiveTexture.Sample(gLinearWrapSampler, input.emissive_texcoord).rgb * emissive_factor;
#endif
    }

    return float4(lighting, saturate(base_color.a));
}
