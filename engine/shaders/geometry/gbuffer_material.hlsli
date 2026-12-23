#ifndef BOREAL_GBUFFER_MATERIAL_HLSLI
#define BOREAL_GBUFFER_MATERIAL_HLSLI

#include "geometry/gbuffer_common.hlsli"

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
    if (factors.material_texture_type != 0)
    {
        const float4 surface = material_texture.Sample(gLinearWrapSampler, texcoord);
        if (factors.material_texture_type == kMetallicRoughnessTexture)
        {
            // glTF packs roughness into G and metallic into B. Each channel scales its material factor.
            material *= surface.gb;
        }
        else if (factors.material_texture_type == kSpecularGlossinessTexture)
        {
            // The factor is stored as roughness, so convert it to glossiness before applying the alpha channel.
            material.r = 1.0 - surface.a * (1.0 - factors.roughness_factor);
            specular.rgb *= surface.rgb;
        }
    }
    return material;
}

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

#endif // BOREAL_GBUFFER_MATERIAL_HLSLI
