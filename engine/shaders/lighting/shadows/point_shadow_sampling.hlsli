#ifndef BOREAL_POINT_SHADOW_SAMPLING_HLSLI
#define BOREAL_POINT_SHADOW_SAMPLING_HLSLI

#include "common/hemisphere_sampling.hlsli"
#include "common/static_samplers.hlsli"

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

float calculatePointShadowVisibility(TextureCube<float> shadow_map, float3 from_light, float3 face_normal, float n_dot_l,
    float near_plane, float far_plane, float source_radius, bool unfiltered)
{
    static const float kPointShadowNormalBiasTexels = 1.5;
    static const float kMinReceiverPlaneProjection = 0.05;

    uint face_width, face_height;
    shadow_map.GetDimensions(face_width, face_height);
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

    if (unfiltered)
    {
        const PointShadowTap tap = getPointShadowTap(receiver, float2(0.0, 0.0));
        const float depth = shadow_map.SampleLevel(gPointClampSampler, tap.direction, 0.0);
        return depth >= tap.comparison_depth ? 1.0 : 0.0;
    }

    if (use_pcss)
        return filterPointShadowPcss(shadow_map, receiver, source_radius_texels);

    return filterPointShadowPcf(shadow_map, receiver);
}

#endif // BOREAL_POINT_SHADOW_SAMPLING_HLSLI
