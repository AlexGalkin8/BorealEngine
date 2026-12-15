#include "blinn_phong_lighting.hlsli"
#include "diffuse_lighting.hlsli"
#include "pbr_lighting.hlsli"
#include "fullscreen_triangle.hlsli"
#include "space_transform.hlsli"
#include "shader_constants.hlsli"
#include "environment_sampling.hlsli"
#include "normal_encoding.hlsli"
#include "point_light_data.hlsli"
#include "hemisphere_sampling.hlsli"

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
Texture2D<float4> gDiffuseSkyVisibility : register(SKY_VISIBILITY_REGISTER);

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

// Match render::ELightingModel.
static const uint kLightingDiffuse = 0;
static const uint kLightingBlinnPhong = 1;
static const uint kLightingPBR = 2;

// Match LightingConstants flags in deferredlightingpass.cpp.
static const uint kSpecularAntiAliasing = 1u;
static const uint kPointShadowStrengthShift = 8;
static const uint kPointShadowRsmFlag = 0x80u;
static const uint kIsolateLighting = 2u;
static const uint kUnfilteredPointShadows = 4u;
static const uint kDiffuseSkyVisibility = 8u;

float getCubeFaceDepth(float3 direction)
{
    const float3 axis_distance = abs(direction);
    return max(axis_distance.x, max(axis_distance.y, axis_distance.z));
}

static const uint kPointPcssFilterSampleCount = 48;
static const uint kPointPcssBlockerSampleCount = kPointPcssFilterSampleCount / 2 + 1;
static const float kMinPointPcssRadius = 1.5;
static const float2 kPointPcssDisk[kPointPcssFilterSampleCount + 1] =
{
    float2(0.1021, 0.0000), float2(-0.1303, 0.1194), float2(0.0200, -0.2273), float2(0.1643, 0.2143),
    float2(-0.3015, -0.0533), float2(0.2856, -0.1817), float2(-0.0955, 0.3554), float2(-0.1822, -0.3508),
    float2(0.3953, 0.1444), float2(-0.4112, 0.1697), float2(0.1982, -0.4236), float2(0.1465, 0.4670),
    float2(-0.4415, -0.2559), float2(0.5180, -0.1139), float2(-0.3161, 0.4496), float2(-0.0730, -0.5635),
    float2(0.4483, 0.3778), float2(-0.6033, 0.0249), float2(0.4401, -0.4379), float2(-0.0294, 0.6367),
    float2(-0.4187, -0.5018), float2(0.6633, 0.0892), float2(-0.5620, 0.3910), float2(0.1536, -0.6826),
    float2(0.3552, 0.6199), float2(-0.6944, -0.2215), float2(0.6745, -0.3116), float2(-0.2922, 0.6982),
    float2(-0.2608, -0.7251), float2(0.6939, 0.3647), float2(-0.7708, 0.2032), float2(0.4381, -0.6814),
    float2(0.1394, 0.8110), float2(-0.6605, -0.5115), float2(0.8449, -0.0700), float2(-0.5840, 0.6313),
    float2(0.0043, -0.8720), float2(0.5939, 0.6547), float2(-0.8918, -0.0826), float2(0.7226, -0.5484),
    float2(-0.1644, 0.9037), float2(-0.4952, -0.7870), float2(0.9075, 0.2487), float2(-0.8470, 0.4346),
    float2(0.3347, -0.9028), float2(0.3671, 0.9018), float2(-0.8894, -0.4215), float2(0.9506, -0.2931),
    float2(0.0, 0.0) // Include the center ray in the blocker search.
};

struct PointShadowReceiver
{
    float3 from_light;
    float3 tangent_step;
    float3 bitangent_step;
    float receiver_plane_distance;
    float2 plane_slopes;
    float min_plane_distance_squared;
    float face_width;
    float texel_width;
    float near_plane;
    float far_plane;
    float projection_scale;
};

struct PointShadowTap
{
    float3 direction;
    float face_distance;
    float receiver_depth;
    float comparison_depth;
};

PointShadowTap getPointShadowTap(PointShadowReceiver receiver, float2 offset)
{
    static const float kPointShadowDepthBiasScale = 0.1;
    PointShadowTap tap;
    tap.direction = receiver.from_light + offset.x * receiver.tangent_step + offset.y * receiver.bitangent_step;
    // Move each comparison to the receiver plane. Dampen the correction for nearly parallel rays.
    const float plane_offset = dot(receiver.plane_slopes, offset);
    const float tap_plane_distance = receiver.receiver_plane_distance + plane_offset;
    const float inverse_plane_distance = tap_plane_distance / max(tap_plane_distance * tap_plane_distance, receiver.min_plane_distance_squared);
    const float ray_scale = 1.0 - plane_offset * inverse_plane_distance;

    // Adjacent faces encode depth along different axes. Project in the face selected by this tap.
    tap.face_distance = getCubeFaceDepth(tap.direction);
    tap.receiver_depth = tap.face_distance * ray_scale - receiver.near_plane * kPointShadowDepthBiasScale;
    tap.comparison_depth = saturate(receiver.projection_scale * (1.0 - receiver.near_plane / max(tap.receiver_depth, receiver.near_plane)));
    return tap;
}

float filterPointShadowPcf(TextureCube<float> shadow_map, PointShadowReceiver receiver)
{
    float visibility = 0.0;
    [unroll]
    for (int y = -1; y <= 1; ++y)
    {
        [unroll]
        for (int x = -1; x <= 1; ++x)
        {
            const PointShadowTap tap = getPointShadowTap(receiver, float2(x, y));
            const float weight = (x == 0 ? 2.0 : 1.0) * (y == 0 ? 2.0 : 1.0);
            visibility += shadow_map.SampleCmpLevelZero(gShadowSampler, tap.direction, tap.comparison_depth) * weight;
        }
    }
    return visibility / 16.0;
}

float2 getPointShadowFaceUv(PointShadowTap tap)
{
    const float3 p = tap.direction / tap.face_distance;
    float2 xy;
    if (abs(p.x) >= abs(p.y) && abs(p.x) >= abs(p.z))
        xy = float2(p.x >= 0.0 ? -p.z : p.z, -p.y);
    else if (abs(p.y) >= abs(p.z))
        xy = float2(p.x, p.y >= 0.0 ? p.z : -p.z);
    else
        xy = float2(p.z >= 0.0 ? p.x : -p.x, -p.y);

    return xy * 0.5 + 0.5;
}

float2 samplePointShadowBlockers(TextureCube<float> shadow_map, PointShadowReceiver receiver, PointShadowTap tap)
{
    const float2 texel = getPointShadowFaceUv(tap) * receiver.face_width - 0.5;
    const float2 edge_distance = min(texel, receiver.face_width - 1.0 - texel);
    const float gather_blend = saturate(min(edge_distance.x, edge_distance.y));
    float2 blockers = 0.0;
    if (gather_blend > 0.0)
    {
        const float2 f = frac(texel);
        // Gather order is lower left, lower right, upper right, upper left.
        float4 weights = float4((1.0 - f.x) * f.y, f.x * f.y, f.x * (1.0 - f.y), (1.0 - f.x) * (1.0 - f.y));
        const float4 depth = shadow_map.GatherRed(gPointClampSampler, tap.direction);
        const float4 linear_depth = receiver.near_plane * receiver.far_plane
            / (receiver.near_plane + (1.0 - depth) * (receiver.far_plane - receiver.near_plane));
        weights *= (1.0 - step(1.0, depth)) * saturate((tap.receiver_depth - linear_depth) / receiver.texel_width);
        blockers = float2(dot(weights, linear_depth / tap.face_distance), dot(weights, 1.0));
    }

    if (gather_blend < 1.0)
    {
        // Adjacent faces store depth along different axes. Restrict each gather to a single face.
        const float depth = shadow_map.SampleLevel(gPointClampSampler, tap.direction, 0.0);
        const float linear_depth = linearizeDepth(depth, receiver.near_plane, receiver.far_plane);
        const float weight = depth < 1.0 ? saturate((tap.receiver_depth - linear_depth) / receiver.texel_width) : 0.0;
        blockers = lerp(float2(linear_depth / tap.face_distance, 1.0) * weight, blockers, gather_blend);
    }
    return blockers;
}

float estimatePointShadowPenumbra(TextureCube<float> shadow_map, PointShadowReceiver receiver, float source_radius_texels)
{
    static const float kMaxPointPcssRadius = 64.0;
    // Limit the footprint so nearby lights and large emitters do not spread the taps too far apart.
    const float search_radius = clamp(source_radius_texels, 1.0, kMaxPointPcssRadius);
    float2 blockers = 0.0;
    [loop]
    for (uint i = 0; i < kPointPcssBlockerSampleCount; ++i)
    {
        const float2 disk = kPointPcssDisk[2 * i];
        const PointShadowTap tap = getPointShadowTap(receiver, disk * search_radius);
        // Taper the outside of the search to reduce radius changes when a distant blocker enters it.
        blockers += samplePointShadowBlockers(shadow_map, receiver, tap) * (1.0 - dot(disk, disk));
    }

    if (blockers.y <= 0.0)
        return 0.0;

    // These fractions share the central receiver ray's distance scale across all cube faces.
    const float blocker_fraction = blockers.x / blockers.y;
    const float radius = clamp(source_radius_texels * (1.0 - blocker_fraction) / blocker_fraction, 0.0, search_radius);
    return radius * smoothstep(0.0, 1.0, blockers.y);
}

float filterPointShadowPcss(TextureCube<float> shadow_map, PointShadowReceiver receiver, float source_radius_texels)
{
    const float radius = estimatePointShadowPenumbra(shadow_map, receiver, source_radius_texels);
    if (radius <= kMinPointPcssRadius)
        return filterPointShadowPcf(shadow_map, receiver);

    float visibility = 0.0;
    float weight_sum = 0.0;
    [loop]
    for (uint i = 0; i < kPointPcssFilterSampleCount; ++i)
    {
        const float2 disk = kPointPcssDisk[i];
        const float weight = 1.0 - 0.5 * dot(disk, disk);
        const PointShadowTap tap = getPointShadowTap(receiver, disk * radius);
        visibility += shadow_map.SampleCmpLevelZero(gShadowSampler, tap.direction, tap.comparison_depth) * weight;
        weight_sum += weight;
    }
    visibility /= weight_sum;

    const float blend = saturate(radius - kMinPointPcssRadius);
    if (blend < 1.0)
        return lerp(filterPointShadowPcf(shadow_map, receiver), visibility, blend);

    return visibility;
}

float calculatePointShadowVisibility(uint shadow_index, float3 from_light, float3 face_normal, float n_dot_l, float near_plane, float far_plane,
    float source_radius)
{
    static const float kPointShadowNormalBiasTexels = 1.5;
    static const float kMinReceiverPlaneProjection = 0.05;

    uint face_width, face_height;
    const uint resource_index = NonUniformResourceIndex(shadow_index);
    gPointShadowMaps[resource_index].GetDimensions(face_width, face_height);
    const float face_distance = getCubeFaceDepth(from_light);
    const float texel_width = 2.0 * face_distance / float(face_width);
    const float source_radius_texels = source_radius / texel_width;
    const bool use_pcss = source_radius_texels > kMinPointPcssRadius;
    // Compare at a point offset from the rasterized face, with more offset at grazing angles.
    from_light += face_normal * (kPointShadowNormalBiasTexels * texel_width * (1.0 - saturate(n_dot_l)));

    const float3 ray_direction = normalize(from_light);
    float3 tangent, bitangent;
    if (use_pcss)
    {
        // Keep the wide disk continuous within each vertical hemisphere, including the downward pole.
        const float hemisphere = ray_direction.y >= 0.0 ? 1.0 : -1.0;
        const float scale = -rcp(hemisphere + ray_direction.y);
        tangent = float3(1.0 + hemisphere * ray_direction.x * ray_direction.x * scale, -hemisphere * ray_direction.x,
            hemisphere * ray_direction.x * ray_direction.z * scale);
        bitangent = cross(ray_direction, tangent);
    }
    else
    {
        buildOrthonormalBasis(ray_direction, tangent, bitangent);
    }

    PointShadowReceiver receiver;
    receiver.from_light = from_light;
    receiver.tangent_step = tangent * texel_width;
    receiver.bitangent_step = bitangent * texel_width;
    receiver.receiver_plane_distance = dot(face_normal, from_light);
    receiver.plane_slopes = float2(dot(face_normal, receiver.tangent_step), dot(face_normal, receiver.bitangent_step));
    const float min_plane_distance = kMinReceiverPlaneProjection * face_distance;
    receiver.min_plane_distance_squared = min_plane_distance * min_plane_distance;
    receiver.face_width = float(face_width);
    receiver.texel_width = texel_width;
    receiver.near_plane = near_plane;
    receiver.far_plane = far_plane;
    receiver.projection_scale = far_plane / (far_plane - near_plane);

    if ((gLightingFlags & kUnfilteredPointShadows) != 0)
    {
        const PointShadowTap tap = getPointShadowTap(receiver, float2(0.0, 0.0));
        const float depth = gPointShadowMaps[resource_index].SampleLevel(gPointClampSampler, tap.direction, 0.0);
        return depth >= tap.comparison_depth ? 1.0 : 0.0;
    }

    if (use_pcss)
        return filterPointShadowPcss(gPointShadowMaps[resource_index], receiver, source_radius_texels);

    return filterPointShadowPcf(gPointShadowMaps[resource_index], receiver);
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
        float3 ambient_visibility = gAmbientOcclusion.SampleLevel(gPointClampSampler, screen_uv, 0.0);
        if ((gLightingFlags & kDiffuseSkyVisibility) != 0)
        {
            // Both terms estimate occlusion. Keep the stronger one where they overlap.
            ambient_visibility = min(ambient_visibility, gDiffuseSkyVisibility.Load(pixel_position).rgb);
        }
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
                    gPointShadowNearPlanes[shadow_index / 4][shadow_index % 4], light.radius,
                    gPointShadowSourceRadii[shadow_index / 4][shadow_index % 4]);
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
