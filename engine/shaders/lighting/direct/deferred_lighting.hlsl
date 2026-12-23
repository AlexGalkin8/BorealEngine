#include "lighting/direct/light_response.hlsli"
#include "common/fullscreen_triangle.hlsli"
#include "common/space_transform.hlsli"
#include "common/shader_constants.hlsli"
#include "lighting/environment_sampling.hlsli"
#include "lighting/surface_material.hlsli"
#include "lighting/direct/point_light_data.hlsli"
#include "lighting/shadows/point_shadow_sampling.hlsli"

Texture2D<float4> gAlbedo : register(t0);
Texture2D<float4> gWorldNormal : register(t1);

Texture2D<float> gDepth : register(t2);
Texture2D<float2> gMaterial : register(t3);
Texture2D<float4> gDiffuseIrradiance : register(t4);
TextureCube<float4> gPrefilteredSpecular : register(t5);
Texture2D<float4> gSpecularBrdfLut : register(t6);
Texture2D<float> gAmbientOcclusion : register(t7);
Texture2D<float> gShadowVisibility : register(t8);
Texture2D<float2> gGeometricNormal : register(t9);
Texture2D<float4> gEmissive : register(t10);
Texture2D<float4> gSpecular : register(t11);
static const uint kMaxPointShadowMaps = POINT_SHADOW_MAP_COUNT;
TextureCube<float> gPointShadowMaps[kMaxPointShadowMaps] : register(t15);

StructuredBuffer<PointLight> gPointLights : register(t12);
Buffer<uint> gPointLightTileMasks : register(t13);
Buffer<uint> gPointLightIndices : register(t14);
Texture2D<float4> gDiffuseSky : register(SKY_IRRADIANCE_REGISTER);

cbuffer Lighting : register(b0)
{
    float3 gDirectionToLight;
    uint gLightingModel;
    float3 gLightGain;
    uint gHasDirectionalLight;
    float4x4 gInverseViewProjection;
    uint gPointLightCount;
    float3 gCameraPosition;
    float4 gPointShadowNearPlanes[kMaxPointShadowMaps / 4];
    uint4 gPointShadowSlots[POINT_SHADOW_SLOT_VECTORS];
    float gDiffuseIblIntensity;
    uint gSpecularMipCount;
    uint gLightingFlags;
    uint gPointTileColumns;
    float4 gPointShadowSourceRadii[kMaxPointShadowMaps / 4];
}

// Match LightingConstants flags in deferredlightingpass.cpp.
static const uint kSpecularAntiAliasing = 1u;
static const uint kPointShadowStrengthShift = 8;
static const uint kIsolateLighting = 2u;
static const uint kUnfilteredPointShadows = 4u;
static const uint kDiffuseSkyIrradiance = 16u;

float4 shadeDeferred(float4 position, uint lighting_model, out float3 specular_ibl, out float3 specular_response,
    out float3 ssgi_source)
{
    specular_ibl = 0.0;
    specular_response = 0.0;
    ssgi_source = 0.0;
    const int3 pixel_position = int3(int2(position.xy), 0);
    const float4 albedo = gAlbedo.Load(pixel_position);
    const float4 normal_data = gWorldNormal.Load(pixel_position);
    const float3 normal = normal_data.xyz;

    const float normal_length_squared = dot(normal, normal);
    if (albedo.a == 0.0)
    {
        return 0.0;
    }
    const float4 emissive_and_occlusion = gEmissive.Load(pixel_position);
    if (isGBufferUnlit(emissive_and_occlusion.a))
    {
        return (gLightingFlags & kIsolateLighting) != 0 ? float4(0.0, 0.0, 0.0, albedo.a) : albedo;
    }
    const float3 emissive = (gLightingFlags & kIsolateLighting) != 0 ? 0.0 : emissive_and_occlusion.rgb;
    if (normal_length_squared <= 0.0)
    {
        ssgi_source = emissive;
        return float4(emissive, albedo.a);
    }

    const float3 unit_normal = normal * rsqrt(normal_length_squared);
    uint width, height;
    gDepth.GetDimensions(width, height);
    const float2 dimensions = float2(width, height);
    const float2 screen_uv = position.xy / dimensions;
    const float3 world_position = reconstructWorldPosition(position.xy, gDepth.Load(pixel_position), dimensions, gInverseViewProjection);
    const float3 to_camera = gCameraPosition - world_position;
    const float view_distance_squared = dot(to_camera, to_camera);
    const float3 view_dir = to_camera * rsqrt(max(view_distance_squared, kMinViewVectorLengthSquared));
    float2 material = lighting_model == kLightingPBR ? gMaterial.Load(pixel_position) : float2(0.0, 0.0);
    if (lighting_model == kLightingPBR && (gLightingFlags & kSpecularAntiAliasing) != 0)
    {
        // Use the same roughness for direct GGX, the specular BRDF LUT and the prefiltered environment.
        material.r = max(material.r, normal_data.w);
    }

    const float4 specular = lighting_model == kLightingPBR ? gSpecular.Load(pixel_position) : float4(0.0, 0.0, 0.0, 0.0);
    float3 f0;
    float diffuse_weight;
    decodeDirectMaterial(albedo.rgb, material.g, specular, f0, diffuse_weight);
    const float3 diffuse_color = albedo.rgb * diffuse_weight;

    float3 lighting = 0.0;
    if (lighting_model == kLightingPBR && gDiffuseIblIntensity > 0.0 && diffuse_weight > 0.0)
    {
        // The traced integral already includes geometric occlusion.
        const float3 irradiance_over_pi = (gLightingFlags & kDiffuseSkyIrradiance) != 0
            ? gDiffuseSky.Load(pixel_position).rgb
            : gAmbientOcclusion.SampleLevel(gPointClampSampler, screen_uv, 0.0) * sampleEquirectangular(gDiffuseIrradiance, unit_normal);
        const float ibl_diffuse_weight = indirectDiffuseWeight(diffuse_weight, specular);
        lighting = gDiffuseIblIntensity * calculateDiffuseIBL(irradiance_over_pi, albedo.rgb, ibl_diffuse_weight);
    }
    // Specular radiance evaluated for the camera does not describe what the SSGI ray sees at the hit.
    ssgi_source = lighting * emissive_and_occlusion.a;

#ifdef SSR_COMPOSITION
    if (lighting_model == kLightingPBR)
#else
    if (lighting_model == kLightingPBR && gSpecularMipCount > 0)
#endif
    {
        const float3 face_normal = decodeOctahedralNormal(gGeometricNormal.Load(pixel_position));
        const float3 specular_normal = correctSpecularNormal(unit_normal, face_normal, view_dir);
        // Use the same corrected normal for the BRDF lookup and the environment direction.
        const float n_dot_v = saturate(dot(specular_normal, view_dir));
        const float3 reflection_dir = reflect(-view_dir, specular_normal);
        const float2 integrated_brdf = gSpecularBrdfLut.SampleLevel(gLinearClampSampler, float2(n_dot_v, material.r), 0).rg;
        const float3 response = calculateSpecularIBL(1.0, integrated_brdf, f0);
        specular_response = response * emissive_and_occlusion.a;
        if (gSpecularMipCount > 0)
        {
            const float lod = material.r * (gSpecularMipCount - 1);
            const float3 filtered_radiance = gPrefilteredSpecular.SampleLevel(gLinearClampSampler, reflection_dir, lod).rgb;
            const float3 environment_specular = filtered_radiance * response;
            lighting += environment_specular;
            specular_ibl = environment_specular * emissive_and_occlusion.a;
        }
    }

    // Material occlusion applies to indirect lighting only.
    lighting *= emissive_and_occlusion.a;

    if (gHasDirectionalLight != 0)
    {
        const float visibility = gShadowVisibility.SampleLevel(gPointClampSampler, screen_uv, 0.0);
        float3 diffuse;
        lighting += visibility * evaluateLightResponse(lighting_model, unit_normal, view_dir, gDirectionToLight, albedo.rgb, diffuse_color,
            material.r, f0, gLightGain, diffuse);
        ssgi_source += visibility * diffuse;
    }

    const float unoccluded_fraction = 1.0 - float((gLightingFlags >> kPointShadowStrengthShift) & 0xffu) / 100.0;
    const uint2 tile = uint2(pixel_position.xy) / kPointLightTileSize;
    const uint word_count = (gPointLightCount + kPointLightMaskBits - 1) / kPointLightMaskBits;
    const uint first_word = (tile.y * gPointTileColumns + tile.x) * word_count;
    for (uint word = 0; word < word_count; ++word)
    {
        const uint first_light = word * kPointLightMaskBits;
        const uint remaining = min(gPointLightCount - first_light, kPointLightMaskBits);
        uint mask = 0xffffffffu >> (kPointLightMaskBits - remaining);
        if (gPointTileColumns != 0)
        {
            mask = gPointLightTileMasks[first_word + word];
        }
        while (mask != 0)
        {
            const uint index = gPointLightIndices[first_light + firstbitlow(mask)];
            mask &= mask - 1u;
            const PointLight light = gPointLights[index];
            const float3 to_light = light.position - world_position;
            const float distance_squared = dot(to_light, to_light);
            const float radius_squared = light.radius * light.radius;
            const float cutoff = pointLightCutoff(distance_squared, radius_squared);
            if (distance_squared <= 0.0 || cutoff == 0.0) // Skip degenerate lights and lights that don't reach the pixel
            {
                continue;
            }
            const float3 light_dir = to_light * rsqrt(distance_squared);
            float visibility = 1.0;
            uint shadow_index = kMaxPointShadowMaps;
            uint packed_slot = 0;
            if (light.casts_shadows != 0)
            {
                const uint packed_slots = gPointShadowSlots[index / 16][(index / 4) % 4];
                packed_slot = packed_slots >> ((index % 4) * 8);
                shadow_index = packed_slot - 1u;
            }
            if (shadow_index < kMaxPointShadowMaps)
            {
                const float3 face_normal = decodeOctahedralNormal(gGeometricNormal.Load(pixel_position));
                const uint resource_index = NonUniformResourceIndex(shadow_index);
                const bool unfiltered = (gLightingFlags & kUnfilteredPointShadows) != 0;
                visibility = calculatePointShadowVisibility(gPointShadowMaps[resource_index], -to_light, face_normal,
                    dot(face_normal, light_dir), gPointShadowNearPlanes[shadow_index / 4][shadow_index % 4],
                    light.radius, gPointShadowSourceRadii[shadow_index / 4][shadow_index % 4], unfiltered);
                visibility += (1.0 - visibility) * unoccluded_fraction;
            }

            const float attenuation = pointLightAttenuation(distance_squared, cutoff);
            if (visibility == 0.0)
            {
                continue;
            }

            float3 diffuse;
            lighting += evaluateLightResponse(lighting_model, unit_normal, view_dir, light_dir, albedo.rgb, diffuse_color, material.r, f0,
                light.light_gain * (visibility * attenuation), diffuse);
            ssgi_source += diffuse;
        }
    }
    ssgi_source += emissive;
    return float4(lighting + emissive, albedo.a);
}

struct LightingOutput
{
    float4 lighting : SV_Target0;
#ifdef SSR_COMPOSITION
    float4 specular_ibl : SV_Target1;
    float4 specular_response : SV_Target2;
#endif
#ifdef SSGI_SOURCE
#ifdef SSR_COMPOSITION
    float4 ssgi_source : SV_Target3;
#else
    float4 ssgi_source : SV_Target1;
#endif
#endif
};

LightingOutput pixelShader(float4 position : SV_POSITION)
{
    float3 specular_ibl, specular_response, ssgi_source;
    LightingOutput output;
    output.lighting = shadeDeferred(position, gLightingModel, specular_ibl, specular_response, ssgi_source);
#ifdef SSR_COMPOSITION
    output.specular_ibl = float4(specular_ibl, 0.0);
    output.specular_response = float4(specular_response, 0.0);
#endif
#ifdef SSGI_SOURCE
    output.ssgi_source = float4(ssgi_source, 0.0);
#endif
    return output;
}
