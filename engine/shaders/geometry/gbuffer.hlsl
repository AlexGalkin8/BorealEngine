#include "geometry/gbuffer_material.hlsli"

VS_OUTPUT vertexShader(VS_INPUT input, uint instance_id : SV_InstanceID)
{
    return transformGBufferVertex(input, instance_id);
}

GBufferData pixelShader(VS_OUTPUT input)
{
#ifdef BOREAL_GPU_GBUFFER
    const GBufferDraw draw = gGBufferDraws[gMeshDraw.first_instance];
    const MeshMaterial material = draw.material;
    const Texture2D<float4> base_color_texture = gGBufferTextures[NonUniformResourceIndex(draw.textures[kBaseColorSlot])];
    const Texture2D<float4> normal_texture = gGBufferTextures[NonUniformResourceIndex(draw.textures[kNormalSlot])];
    const Texture2D<float4> material_texture = gGBufferTextures[NonUniformResourceIndex(draw.textures[kMaterialSlot])];
    const Texture2D<float4> emissive_texture = gGBufferTextures[NonUniformResourceIndex(draw.textures[kEmissiveSlot])];
    const Texture2D<float4> occlusion_texture = gGBufferTextures[NonUniformResourceIndex(draw.textures[kOcclusionSlot])];
#else
    const MeshMaterial material = loadMeshMaterial();
    const Texture2D<float4> base_color_texture = gBaseColorTexture;
    const Texture2D<float4> normal_texture = gNormalTexture;
    const Texture2D<float4> material_texture = gMaterialTexture;
    const Texture2D<float4> emissive_texture = gEmissiveTexture;
    const Texture2D<float4> occlusion_texture = gOcclusionTexture;
#endif
    const float4 base_color = sampleBaseColor(base_color_texture, input.texcoord, material.flags);
    // Evaluate quad derivatives before alpha testing so masked pixels retain a valid normal footprint.
    float3 face_normal;
    const float3 world_normal = calculateWorldNormal(input, normal_texture, material.normal_scale, material.flags, face_normal);
    float4 specular;
    const float2 surface = calculateMaterial(input.metallic_roughness_texcoord, material, material_texture, specular);
    const float specular_roughness = calculateSpecularRoughness(surface.r, world_normal);
    clipMaterialAlpha(base_color.a, input.color.a, material.base_color_factor.a, material.alpha_cutoff);
    const float2 encoded_face_normal = any(face_normal != 0.0) ? encodeOctahedralNormal(face_normal) : float2(0.0, 0.0);
    const float surface_offset = calculateSmoothSurfaceOffset(input, face_normal);
    float3 emissive = 0.0;
    const bool unlit = isUnlitMaterial(material.flags);
    if (!unlit && any(material.emissive_factor > 0.0))
    {
        emissive = emissive_texture.Sample(gLinearWrapSampler, input.emissive_texcoord).rgb * material.emissive_factor;
    }
    // Negative alpha identifies unlit materials. Lit materials store occlusion in [0, 1].
    const float occlusion = unlit ? kGBufferUnlit : sampleMaterialOcclusion(occlusion_texture, input.occlusion_texcoord, material.occlusion_strength);
    const float3 albedo = base_color.rgb * input.color.rgb * material.base_color_factor.rgb;
    const float2 motion = calculateMotionVector(input.current_clip_position, input.previous_clip_position);
    return encodeGBuffer(albedo, world_normal, specular_roughness, surface, motion, encoded_face_normal,
        surface_offset, emissive, occlusion, specular);
}
