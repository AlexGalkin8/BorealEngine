#include "mesh_material.hlsli"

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

#include "mesh_transform.hlsli"
#include "mesh_motion.hlsli"
#include "normal_encoding.hlsli"
#include "shader_constants.hlsli"
#include "space_transform.hlsli"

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

struct GBUFFER_OUTPUT
{
    float4 base_color : SV_Target0;
    float4 world_normal : SV_Target1;
    float2 material : SV_Target2;
    float2 motion : SV_Target3;
    float4 geometric_normal : SV_Target4;
    float4 emissive : SV_Target5;
    float4 specular : SV_Target6;
};

VS_OUTPUT vertexShader(VS_INPUT input, uint instance_id : SV_InstanceID)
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

float3 calculateWorldNormal(VS_OUTPUT input, Texture2D<float4> normal_texture, float normal_scale, uint material_flags, out float3 face_normal)
{
    const float3 position_dx = ddx(input.world_position);
    const float3 position_dy = ddy(input.world_position);
    const float2 uv_dx = ddx(input.normal_texcoord);
    const float2 uv_dy = ddy(input.normal_texcoord);
    const float3 geometric_normal = cross(position_dx, position_dy);
    const float geometric_length_squared = dot(geometric_normal, geometric_normal);

    float3 base_normal = 0.0;
    if (dot(input.world_normal, input.world_normal) > 0.0)
    {
        base_normal = normalize(input.world_normal);
    }
    else
    {
        base_normal = geometric_normal * rsqrt(max(geometric_length_squared, kMinGeometricNormalLengthSquared));
    }

    // Keep the geometric normal separate from the smooth or normal-mapped lighting normal.
    face_normal = geometric_length_squared > 0.0 ? geometric_normal * rsqrt(geometric_length_squared) : base_normal;
    const float facing = dot(base_normal, geometric_normal) < 0.0 ? -1.0 : 1.0;
    if (normal_scale == 0.0)
    {
        return facing * base_normal;
    }

    float3 tangent = input.world_tangent.xyz;
    float handedness = input.world_tangent.w;
    if (handedness == 0.0)
    {
        const float uv_sign = sign(uv_dx.x * uv_dy.y - uv_dx.y * uv_dy.x);
        tangent = uv_sign * (uv_dy.y * position_dx - uv_dx.y * position_dy);
        const float3 bitangent = uv_sign * (uv_dx.x * position_dy - uv_dy.x * position_dx);
        handedness = sign(dot(cross(base_normal, tangent), bitangent));
    }
    tangent -= base_normal * dot(base_normal, tangent);
    if (dot(tangent, tangent) <= 0.0 || handedness == 0.0)
    {
        return facing * base_normal;
    }

    tangent = normalize(tangent);
    const float3 bitangent = cross(base_normal, tangent) * sign(handedness);
    const float3 sample_rgb = normal_texture.SampleGrad(gLinearWrapSampler, input.normal_texcoord, uv_dx, uv_dy).rgb;
    float3 mapped = decodeMaterialNormal(sample_rgb, material_flags);
    mapped.xy *= normal_scale;
    const float3 world_normal = tangent * mapped.x + bitangent * mapped.y + base_normal * mapped.z;
    return dot(world_normal, world_normal) > 0.0 ? facing * normalize(world_normal) : facing * base_normal;
}


float2 calculateMotionVector(float4 current_clip_position, float4 previous_clip_position)
{
    if (previous_clip_position.w <= 0.0)
    {
        return float2(0.0, 0.0);
    }

    const float2 current_uv = ndcToUv(perspectiveDivide(current_clip_position).xy);
    const float2 previous_uv = ndcToUv(perspectiveDivide(previous_clip_position).xy);
    return previous_uv - current_uv;
}


float2 calculateMaterial(float2 texcoord, MeshMaterial factors, Texture2D<float4> material_texture, out float4 specular)
{
    // The G-buffer stores roughness in R and metallic in G. Use the material factors when no texture is present.
    float2 material = float2(factors.roughness_factor, factors.metallic_factor);
    specular = 0.0;
    if ((factors.flags & kMaterialFlagSpecularGlossiness) != 0)
    {
        const uint3 shifts = kMaterialSpecularFactorShift + uint3(0, 8, 16);
        specular = float4(float3((factors.flags >> shifts) & 255u) / 255.0, 1.0);
    }
    if (factors.texture_type != 0)
    {
        const float4 surface = material_texture.Sample(gLinearWrapSampler, texcoord);
        if (factors.texture_type == kMetallicRoughnessTexture)
        {
            // glTF packs roughness into G and metallic into B. Each channel scales its material factor.
            material *= surface.gb;
        }
        else if (factors.texture_type == kSpecularGlossinessTexture)
        {
            // The factor is stored as roughness, so convert it to glossiness before applying the alpha channel.
            material.r = 1.0 - surface.a * (1.0 - factors.roughness_factor);
            specular.rgb *= surface.rgb;
        }
    }
    return material;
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


#if defined(BOREAL_POINT_RSM)
#include "gi/ssgi_material.hlsli"

struct RsmCaptureOutput
{
    float4 reflectance : SV_Target0;
    float2 normal : SV_Target1;
};

RsmCaptureOutput pixelShader(VS_OUTPUT input)
{
    const float4 base_color = sampleBaseColor(input.texcoord);
    float3 face_normal;
    const float3 normal = calculateWorldNormal(input, gNormalTexture, gNormalScale, gMaterialFlags, face_normal);
    float4 specular;
    const float2 material = calculateMaterial(input.metallic_roughness_texcoord, loadMeshMaterial(), gMaterialTexture, specular);
    clipMaterialAlpha(base_color.a, input.color.a);

    RsmCaptureOutput output;
    const float3 albedo = base_color.rgb * input.color.rgb * gBaseColorFactor.rgb;
    output.reflectance = float4(calculateSsgiDiffuseReflectance(albedo, material.g, specular, isUnlitMaterial() ? 0.0 : 1.0), 1.0);
    output.normal = encodeOctahedralNormal(normal);
    return output;
}
#elif !defined(BOREAL_TERRAIN_GBUFFER)
float calculateSmoothSurfaceOffset(VS_OUTPUT input, float3 face_normal)
{
    const float normal_length_squared = dot(input.world_normal, input.world_normal);
    if (normal_length_squared <= kMinGeometricNormalLengthSquared)
    {
        return 0.0;
    }

    // Interpolating the planes' constants gives a smooth surface estimate without displacing the rasterized mesh.
    const float signed_offset = input.tangent_plane.w - dot(input.tangent_plane.xyz, input.world_normal);
    const float facing = sign(dot(input.world_normal, face_normal));
    return max(0.0, facing * signed_offset * rsqrt(normal_length_squared));
}

GBUFFER_OUTPUT pixelShader(VS_OUTPUT input)
{
#ifdef BOREAL_GPU_GBUFFER
    const GBufferDraw draw = gGBufferDraws[gMeshDrawOffset];
    const MeshMaterial material = draw.material;
    const Texture2D<float4> base_color_texture = gGBufferTextures[NonUniformResourceIndex(draw.base_color_texture)];
    const Texture2D<float4> normal_texture = gGBufferTextures[NonUniformResourceIndex(draw.normal_texture)];
    const Texture2D<float4> material_texture = gGBufferTextures[NonUniformResourceIndex(draw.material_texture)];
    const Texture2D<float4> emissive_texture = gGBufferTextures[NonUniformResourceIndex(draw.emissive_texture)];
    const Texture2D<float4> occlusion_texture = gGBufferTextures[NonUniformResourceIndex(draw.occlusion_texture)];
#else
    const MeshMaterial material = loadMeshMaterial();
    const Texture2D<float4> base_color_texture = gBaseColorTexture;
    const Texture2D<float4> normal_texture = gNormalTexture;
    const Texture2D<float4> material_texture = gMaterialTexture;
    const Texture2D<float4> emissive_texture = gEmissiveTexture;
    const Texture2D<float4> occlusion_texture = gOcclusionTexture;
#endif
    GBUFFER_OUTPUT output;
    const float4 base_color = sampleBaseColor(base_color_texture, input.texcoord, material.flags);
    // Evaluate quad derivatives before alpha testing so masked pixels retain a valid normal footprint.
    float3 face_normal;
    const float3 world_normal = calculateWorldNormal(input, normal_texture, material.normal_scale, material.flags, face_normal);
    output.material = calculateMaterial(input.metallic_roughness_texcoord, material, material_texture, output.specular);
    const float specular_roughness = calculateSpecularRoughness(output.material.r, world_normal);
    clipMaterialAlpha(base_color.a, input.color.a, material.base_color_factor.a, material.alpha_cutoff);
    output.motion = calculateMotionVector(input.current_clip_position, input.previous_clip_position);
    output.base_color = float4(base_color.rgb * input.color.rgb * material.base_color_factor.rgb, 1.0);
    // Keep the asset roughness in the material target and the filtered value with the shading normal.
    output.world_normal = float4(world_normal, specular_roughness);
    const float2 encoded_face_normal = any(face_normal != 0.0) ? encodeOctahedralNormal(face_normal) : float2(0.0, 0.0);
    output.geometric_normal = float4(encoded_face_normal, calculateSmoothSurfaceOffset(input, face_normal), 0.0);
    float3 emissive = 0.0;
    const bool unlit = isUnlitMaterial(material.flags);
    if (!unlit && any(material.emissive_factor > 0.0))
    {
        emissive = emissive_texture.Sample(gLinearWrapSampler, input.emissive_texcoord).rgb * material.emissive_factor;
    }
    // Negative alpha identifies unlit materials. Lit materials store occlusion in [0, 1].
    const float occlusion = unlit ? -1.0 : sampleMaterialOcclusion(occlusion_texture, input.occlusion_texcoord, material.occlusion_strength);
    output.emissive = float4(emissive, occlusion);
    return output;
}
#endif
