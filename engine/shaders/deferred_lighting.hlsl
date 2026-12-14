#include "blinn_phong_lighting.hlsli"
#include "diffuse_lighting.hlsli"
#include "pbr_lighting.hlsli"
#include "fullscreen_triangle.hlsli"
#include "space_transform.hlsli"
#include "shader_constants.hlsli"
#include "environment_sampling.hlsli"
#include "normal_encoding.hlsli"
#include "point_light_data.hlsli"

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
}

// Match render::ELightingModel.
static const uint kLightingDiffuse = 0;
static const uint kLightingBlinnPhong = 1;
static const uint kLightingPBR = 2;

// Match LightingConstants flags in deferredlightingpass.cpp.
static const uint kSpecularAntiAliasing = 1u;
static const uint kPointShadowStrengthShift = 8;
static const uint kPointShadowRsmFlag = 0x80u;
static const uint kIsolateLighting = 2u;

float getCubeFaceDepth(float3 direction)
{
    const float3 axis_distance = abs(direction);
    return max(axis_distance.x, max(axis_distance.y, axis_distance.z));
}

float calculatePointShadowVisibility(uint shadow_index, float3 from_light, float3 face_normal, float n_dot_l, float near_plane, float far_plane)
{
    static const float kPointShadowNormalBiasTexels = 1.5;
    static const float kPointShadowDepthBiasScale = 0.1;
    static const float kMinReceiverPlaneProjection = 0.05;

    uint face_width, face_height;
    const uint resource_index = NonUniformResourceIndex(shadow_index);
    gPointShadowMaps[resource_index].GetDimensions(face_width, face_height);
    const float face_distance = getCubeFaceDepth(from_light);
    const float texel_width = 2.0 * face_distance / float(face_width);
    // Compare at a point offset from the rasterized face, with more offset at grazing angles.
    from_light += face_normal * (kPointShadowNormalBiasTexels * texel_width * (1.0 - saturate(n_dot_l)));

    // Offset directions in a frame that stays the same when the dominant cube face changes.
    const float3 ray_direction = normalize(from_light);
    const float3 axis = abs(ray_direction.y) < 0.99 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
    const float3 tangent_step = normalize(cross(axis, ray_direction)) * texel_width;
    const float3 bitangent_step = cross(ray_direction, tangent_step);
    const float receiver_plane_distance = dot(face_normal, from_light);
    const float2 plane_slopes = float2(dot(face_normal, tangent_step), dot(face_normal, bitangent_step));
    const float min_plane_distance = kMinReceiverPlaneProjection * face_distance;
    const float min_plane_distance_squared = min_plane_distance * min_plane_distance;
    const float depth_bias = near_plane * kPointShadowDepthBiasScale;
    const float projection_scale = far_plane / (far_plane - near_plane);

    float visibility = 0.0;
    [unroll]
    for (int y = -1; y <= 1; ++y)
    {
        [unroll]
        for (int x = -1; x <= 1; ++x)
        {
            const float3 tap_direction = from_light + x * tangent_step + y * bitangent_step;
            // Move each comparison to the receiver plane. Dampen the correction for nearly parallel rays.
            const float plane_offset = dot(plane_slopes, float2(x, y));
            const float tap_plane_distance = receiver_plane_distance + plane_offset;
            const float inverse_plane_distance = tap_plane_distance / max(tap_plane_distance * tap_plane_distance, min_plane_distance_squared);
            const float ray_scale = 1.0 - plane_offset * inverse_plane_distance;

            // Adjacent faces encode depth along different axes, so project using the face selected by this tap.
            const float receiver_depth = getCubeFaceDepth(tap_direction) * ray_scale - depth_bias;
            const float projected_depth = saturate(projection_scale * (1.0 - near_plane / max(receiver_depth, near_plane)));
            const float weight = (x == 0 ? 2.0 : 1.0) * (y == 0 ? 2.0 : 1.0);
            visibility += gPointShadowMaps[resource_index].SampleCmpLevelZero(gShadowSampler, tap_direction, projected_depth) * weight;
        }
    }
    return visibility / 16.0;
}

float3 evaluateLightResponse(uint lighting_model, float3 normal, float3 view_dir, float3 light_dir,
    float3 albedo, float3 diffuse_color, float roughness, float3 f0, float3 incident_radiance, out float3 diffuse)
{
    diffuse = 0.0;
    const float n_dot_l = saturate(dot(normal, light_dir));
    if (n_dot_l == 0.0)
    {
        return 0.0;
    }

    float3 response;
    switch (lighting_model)
    {
    case kLightingBlinnPhong:
        response = calculateBlinnPhongLighting(normal, view_dir, light_dir, albedo, n_dot_l, diffuse);
        break;
    case kLightingPBR:
        response = calculatePBRLighting(normal, view_dir, light_dir, diffuse_color, roughness, f0, n_dot_l, diffuse);
        break;
    default:
        diffuse = calculateDiffuseLighting(albedo, n_dot_l);
        response = diffuse;
        break;
    }
    diffuse *= incident_radiance;
    return incident_radiance * response;
}

float4 shadeDeferred(float4 position, uint lighting_model, out float3 specular_ibl, out float3 specular_response,
    out float3 ssgi_source, out float4 rsm_source)
{
    specular_ibl = 0.0;
    specular_response = 0.0;
    ssgi_source = 0.0;
    rsm_source = 0.0;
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
    if (emissive_and_occlusion.a < 0.0)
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
    const bool use_specular_glossiness = specular.a > 0.0;
    const float3 f0 = use_specular_glossiness ? specular.rgb : lerp(kDielectricF0, albedo.rgb, material.g);
    const float diffuse_weight = use_specular_glossiness ? 1.0 - max(f0.r, max(f0.g, f0.b)) : 1.0 - material.g;
    const float3 diffuse_color = albedo.rgb * diffuse_weight;

    float3 lighting = 0.0;
    if (lighting_model == kLightingPBR && gDiffuseIblIntensity > 0.0 && diffuse_weight > 0.0)
    {
        const float3 irradiance_over_pi = sampleEquirectangular(gDiffuseIrradiance, unit_normal);
        const float ambient_visibility = gAmbientOcclusion.SampleLevel(gPointClampSampler, screen_uv, 0.0);
        const float ibl_diffuse_weight = use_specular_glossiness ? diffuse_weight : diffuse_weight * (1.0 - kDielectricF0);
        lighting = gDiffuseIblIntensity * ambient_visibility * calculateDiffuseIBL(irradiance_over_pi, albedo.rgb, ibl_diffuse_weight);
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
            const float cutoff = saturate(1.0 - distance_squared / radius_squared);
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
                shadow_index = (packed_slot & (kPointShadowRsmFlag - 1u)) - 1u;
            }
            if (shadow_index < kMaxPointShadowMaps)
            {
                const float3 face_normal = decodeOctahedralNormal(gGeometricNormal.Load(pixel_position));
                visibility = calculatePointShadowVisibility(shadow_index, -to_light, face_normal, dot(face_normal, light_dir),
                    gPointShadowNearPlanes[shadow_index / 4][shadow_index % 4], light.radius);
                visibility += (1.0 - visibility) * unoccluded_fraction;
            }

            const float attenuation = cutoff * cutoff / max(distance_squared, 0.01);
#ifdef SSGI_RSM_SOURCE
            // Only captured lights share coverage with RSM. Alpha stores their unshadowed diffuse estimate for the receiver.
            const bool has_rsm_capture = (packed_slot & kPointShadowRsmFlag) != 0;
            if (has_rsm_capture)
            {
                const float cosine = saturate(dot(unit_normal, light_dir));
                const float3 unshadowed_diffuse = diffuse_color * light.light_gain * (attenuation * cosine / kPi);
                rsm_source.a += dot(max(unshadowed_diffuse, 0.0), kLinearRec709LuminanceWeights);
            }
#endif
            if (visibility == 0.0)
            {
                continue;
            }

            float3 diffuse;
            lighting += evaluateLightResponse(lighting_model, unit_normal, view_dir, light_dir, albedo.rgb, diffuse_color, material.r, f0,
                light.light_gain * (visibility * attenuation), diffuse);
#ifdef SSGI_RSM_SOURCE
            if (has_rsm_capture)
            {
                rsm_source.rgb += diffuse;
                continue;
            }
#endif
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
#ifdef SSGI_RSM_SOURCE
    float4 rsm_source : SV_Target4;
#endif
#else
    float4 ssgi_source : SV_Target1;
#ifdef SSGI_RSM_SOURCE
    float4 rsm_source : SV_Target2;
#endif
#endif
#endif
};

LightingOutput pixelShader(float4 position : SV_POSITION)
{
    float3 specular_ibl, specular_response, ssgi_source;
    float4 rsm_source;
    LightingOutput output;
    output.lighting = shadeDeferred(position, gLightingModel, specular_ibl, specular_response, ssgi_source, rsm_source);
#ifdef SSR_COMPOSITION
    output.specular_ibl = float4(specular_ibl, 0.0);
    output.specular_response = float4(specular_response, 0.0);
#endif
#ifdef SSGI_SOURCE
    output.ssgi_source = float4(ssgi_source, 0.0);
#endif
#ifdef SSGI_RSM_SOURCE
    output.rsm_source = rsm_source;
#endif
    return output;
}
