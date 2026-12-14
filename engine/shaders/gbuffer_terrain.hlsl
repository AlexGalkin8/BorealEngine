#define BOREAL_TERRAIN_GBUFFER
#include "gbuffer.hlsl"

Texture2D<float4> gCoverAlbedo : register(t5);
Texture2D<float4> gCoverNormal : register(t6);
Texture2D<float4> gCoverMaterial : register(t7);
Texture2D<float4> gCoverEmissive : register(t8);
Texture2D<float4> gCoverOcclusion : register(t9);

// The first 14 DWORDs match MaterialConstants, followed by the cover-to-ground UV scale.
cbuffer TerrainCoverCB : register(b3)
{
    float4 gCoverBaseColorFactor;
    float3 gCoverEmissiveFactor;
    float gCoverNormalScale;
    float gCoverRoughnessFactor;
    float gCoverMetallicFactor;
    uint gCoverMaterialTextureType;
    float gCoverAlphaCutoff;
    uint gCoverFlags;
    float gCoverOcclusionStrength;
    float gCoverUvScale;
}

struct TerrainProjection
{
    float3 position;
    float3 dx;
    float3 dy;
    float3 weights;
};

float4 sampleTerrainTexture(Texture2D<float4> texture_map, TerrainProjection projection)
{
    float4 value = 0.0;
    [branch] if (projection.weights.x > 0.0)
    {
        value += projection.weights.x * texture_map.SampleGrad(gLinearWrapSampler, projection.position.zy, projection.dx.zy, projection.dy.zy);
    }
    [branch] if (projection.weights.y > 0.0)
    {
        value += projection.weights.y * texture_map.SampleGrad(gLinearWrapSampler, projection.position.xz, projection.dx.xz, projection.dy.xz);
    }
    [branch] if (projection.weights.z > 0.0)
    {
        value += projection.weights.z * texture_map.SampleGrad(gLinearWrapSampler, projection.position.xy, projection.dx.xy, projection.dy.xy);
    }
    return value;
}

float2 normalSlope(Texture2D<float4> normal_map, float2 uv, float2 uv_dx, float2 uv_dy, uint flags)
{
    const float3 mapped = decodeMaterialNormal(normal_map.SampleGrad(gLinearWrapSampler, uv, uv_dx, uv_dy).rgb, flags);
    return mapped.xy / max(mapped.z, 0.125);
}

float3 sampleTerrainNormal(Texture2D<float4> normal_map, TerrainProjection projection, float3 normal, float normal_scale, uint flags)
{
    if (normal_scale == 0.0)
    {
        return normal;
    }

    // Blend height gradients in world space, then project onto the terrain tangent plane.
    // A neutral normal map contributes no slope, so it preserves the mesh normal.
    float3 slope = 0.0;
    [branch] if (projection.weights.x > 0.0)
    {
        slope.zy += projection.weights.x * normalSlope(normal_map, projection.position.zy, projection.dx.zy, projection.dy.zy, flags);
    }
    [branch] if (projection.weights.y > 0.0)
    {
        slope.xz += projection.weights.y * normalSlope(normal_map, projection.position.xz, projection.dx.xz, projection.dy.xz, flags);
    }
    [branch] if (projection.weights.z > 0.0)
    {
        slope.xy += projection.weights.z * normalSlope(normal_map, projection.position.xy, projection.dx.xy, projection.dy.xy, flags);
    }
    slope -= normal * dot(normal, slope);
    return normalize(normal + normal_scale * slope);
}

struct TerrainSurface
{
    float3 albedo;
    float3 normal;
    float2 material;
    float3 emissive;
    float occlusion;
};

TerrainSurface sampleTerrainSurface(TerrainProjection projection, float3 mesh_normal,
    Texture2D<float4> albedo_map, Texture2D<float4> normal_map, Texture2D<float4> material_map,
    Texture2D<float4> emissive_map, Texture2D<float4> occlusion_map, float3 albedo_factor, float3 emissive_factor,
    float normal_scale, float2 material_factor, uint material_texture_type, float occlusion_strength, uint flags)
{
    TerrainSurface surface;
    surface.albedo = sampleTerrainTexture(albedo_map, projection).rgb * albedo_factor;
    surface.normal = sampleTerrainNormal(normal_map, projection, mesh_normal, normal_scale, flags);
    surface.material = material_factor;
    if (material_texture_type == kMetallicRoughnessTexture)
    {
        surface.material *= sampleTerrainTexture(material_map, projection).gb;
    }
    surface.emissive = 0.0;
    if (any(emissive_factor > 0.0))
    {
        surface.emissive = sampleTerrainTexture(emissive_map, projection).rgb * emissive_factor;
    }
    surface.occlusion = 1.0;
    if (occlusion_strength > 0.0)
    {
        surface.occlusion = lerp(1.0, sampleTerrainTexture(occlusion_map, projection).r, occlusion_strength);
    }
    return surface;
}

GBUFFER_OUTPUT pixelShader(VS_OUTPUT input)
{
    const float3 geometric_normal = cross(ddx(input.world_position), ddy(input.world_position));
    const float3 mesh_normal = normalize(input.world_normal);
    const float3 face_normal = dot(geometric_normal, geometric_normal) > 0.0 ? normalize(geometric_normal) : mesh_normal;
    const float facing = dot(mesh_normal, face_normal) < 0.0 ? -1.0 : 1.0;

    TerrainProjection projection;
    projection.position = float3(input.texcoord.x, input.normal_texcoord.x, input.texcoord.y);
    projection.dx = ddx(projection.position);
    projection.dy = ddy(projection.position);

    // Allow the additional projections to fade to zero on gentle slopes.
    float3 weights = pow(abs(mesh_normal), 4.0);
    weights.xz *= 1.0 - smoothstep(0.85, 0.96, abs(mesh_normal.y));
    projection.weights = weights / dot(weights, 1.0.xxx);

    const float cover = gCoverUvScale > 0.0 ? 1.0 - saturate(input.color.a) : 0.0;
    TerrainSurface surface = (TerrainSurface)0;
    [branch] if (cover < 1.0)
    {
        surface = sampleTerrainSurface(projection, mesh_normal, gBaseColorTexture, gNormalTexture, gMaterialTexture, gEmissiveTexture,
            gOcclusionTexture, gBaseColorFactor.rgb, gEmissiveFactor, gNormalScale, float2(gRoughnessFactor, gMetallicFactor),
            gMaterialTextureType, gOcclusionStrength, gMaterialFlags);
    }
    [branch] if (cover > 0.0)
    {
        projection.position *= gCoverUvScale;
        projection.dx *= gCoverUvScale;
        projection.dy *= gCoverUvScale;
        const TerrainSurface grass = sampleTerrainSurface(projection, mesh_normal, gCoverAlbedo, gCoverNormal, gCoverMaterial,
            gCoverEmissive, gCoverOcclusion, gCoverBaseColorFactor.rgb, gCoverEmissiveFactor, gCoverNormalScale,
            float2(gCoverRoughnessFactor, gCoverMetallicFactor), gCoverMaterialTextureType, gCoverOcclusionStrength, gCoverFlags);
        surface.albedo = lerp(surface.albedo, grass.albedo, cover);
        surface.normal = normalize(lerp(surface.normal, grass.normal, cover));
        surface.material = lerp(surface.material, grass.material, cover);
        surface.emissive = lerp(surface.emissive, grass.emissive, cover);
        surface.occlusion = lerp(surface.occlusion, grass.occlusion, cover);
    }

    const float3 world_normal = facing * surface.normal;
    GBUFFER_OUTPUT output;
    output.base_color = float4(surface.albedo * input.color.rgb, 1.0);
    output.world_normal = float4(world_normal, calculateSpecularRoughness(surface.material.r, world_normal));
    output.material = surface.material;
    output.motion = calculateMotionVector(input.current_clip_position, input.previous_clip_position);
    output.geometric_normal = float4(encodeOctahedralNormal(face_normal), 0.0, 0.0);
    output.emissive = float4(surface.emissive, surface.occlusion);
    output.specular = 0.0;
    return output;
}
