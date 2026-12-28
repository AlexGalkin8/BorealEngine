#ifndef BOREAL_RAY_MATERIAL_HLSLI
#define BOREAL_RAY_MATERIAL_HLSLI

#include "raytracing/ray_surface.hlsli"
#define BOREAL_MESH_MATERIAL_NO_BINDINGS
#include "geometry/mesh_material.hlsli"
#include "lighting/surface_material.hlsli"

// Shared bindless material inputs for diffuse, specular and subsequent hit shading.
StructuredBuffer<RaySurfaceMaterial> gMaterials : register(t6);
StructuredBuffer<RaySurfaceVertex> gSurfaceVertices : register(t7);
Texture2D<float4> gMaterialTextures[] : register(t8);

// Approximate a diffuse ray's angular footprint. Specular rays use the trace
// pixel footprint and receiver roughness to select a narrower cone.
static const float kDiffuseMaterialConeSpread = 1.0 / 64.0;

float getHitMaterialLogFootprint(float distance, float incidence, float cone_spread)
{
    const float width = distance * cone_spread / max(abs(incidence), 0.25);
    return log2(max(width, 1e-5));
}

float getHitMaterialMip(Texture2D<float4> texture_source, float2 uv_ab, float2 uv_ac,
    float3 gradient_b, float3 gradient_c, float log_footprint)
{
    uint width, height, mip_count;
    texture_source.GetDimensions(0, width, height, mip_count);
    if (mip_count <= 1)
    {
        return 0.0;
    }

    // Convert the world-space footprint to texels using the triangle's UV gradients.
    const float2 dimensions = float2(width, height);
    const float2 texel_ab = uv_ab * dimensions;
    const float2 texel_ac = uv_ac * dimensions;
    const float3 gradient_u = texel_ab.x * gradient_b + texel_ac.x * gradient_c;
    const float3 gradient_v = texel_ab.y * gradient_b + texel_ac.y * gradient_c;
    const float density_squared = max(dot(gradient_u, gradient_u), dot(gradient_v, gradient_v));
    const float mip = log_footprint + 0.5 * log2(max(density_squared, 1e-20));
    return clamp(mip, 0.0, float(mip_count - 1));
}

#ifdef BOREAL_RAY_MESH_DECALS
#include "geometry/mesh_decal_query.hlsli"
#endif

float4 unpackHitTangent(uint packed)
{
    const int3 components = asint(packed << uint3(22, 12, 2)) >> 22;
    return float4(float3(components) / 511.0, float(asint(packed) >> 30));
}

float3 mapHitNormal(RaySurfaceMaterial material, RaySurfaceVertex a, RaySurfaceVertex b, RaySurfaceVertex c,
    float3 weights, float3 base_normal, float3 geometric_normal, float3 ab, float3 ac,
    float3 gradient_b, float3 gradient_c, float log_footprint)
{
    const float2 uv_ab = b.normal_uv - a.normal_uv;
    const float2 uv_ac = c.normal_uv - a.normal_uv;
    const float4 local = unpackHitTangent(a.tangent) * weights.x + unpackHitTangent(b.tangent) * weights.y +
        unpackHitTangent(c.tangent) * weights.z;
    float3 tangent = material.tangent_x * local.x + material.tangent_y * local.y + material.tangent_z * local.z;
    float handedness = local.w * material.world_sign;
    if (handedness == 0.0)
    {
        // Triangle edges replace the screen derivatives used by the G-buffer for meshes without tangents.
        const float uv_sign = sign(uv_ab.x * uv_ac.y - uv_ab.y * uv_ac.x);
        tangent = uv_sign * (uv_ac.y * ab - uv_ab.y * ac);
        const float3 bitangent = uv_sign * (uv_ab.x * ac - uv_ac.x * ab);
        handedness = sign(dot(cross(base_normal, tangent), bitangent));
    }
    tangent -= base_normal * dot(base_normal, tangent);
    if (dot(tangent, tangent) <= 1e-20 || handedness == 0.0)
    {
        return base_normal;
    }
    tangent = normalize(tangent);
    const float3 bitangent = cross(base_normal, tangent) * sign(handedness);
    const float2 uv = a.normal_uv * weights.x + b.normal_uv * weights.y + c.normal_uv * weights.z;
    const Texture2D<float4> texture_source = gMaterialTextures[NonUniformResourceIndex(material.normal_texture)];
    const float mip = getHitMaterialMip(texture_source, uv_ab, uv_ac, gradient_b, gradient_c, log_footprint);
    float3 mapped = decodeMaterialNormal(texture_source.SampleLevel(gLinearWrapSampler, uv, mip).rgb, material.flags);
    mapped.xy *= material.normal_scale;
    const float3 normal = tangent * mapped.x + bitangent * mapped.y + base_normal * mapped.z;
    return dot(normal, geometric_normal) > 0.0 ? correctRayShadingNormal(normal, geometric_normal) : base_normal;
}

struct HitMaterial
{
    float3 base_color;
    float3 diffuse_color;
    float3 f0;
    float roughness;
    float3 indirect_reflectance;
};

HitMaterial decodeHitMaterial(float3 base_color, float metallic, float roughness, float4 specular)
{
    HitMaterial result;
    float diffuse_weight;
    decodeDirectMaterial(base_color, saturate(metallic), specular, result.f0, diffuse_weight);
    result.base_color = base_color;
    result.diffuse_color = base_color * diffuse_weight;
    result.roughness = saturate(roughness);
    result.indirect_reflectance = base_color * indirectDiffuseWeight(diffuse_weight, specular);
    return result;
}

HitMaterial loadHitMaterial(StructuredBuffer<RaySurfaceTriangle> triangles, RayTracingHit hit,
    float3 position, float3 ab, float3 ac, float log_footprint, float3 geometric_normal, bool need_normal, out float3 shading_normal)
{
    const RaySurfaceTriangle hit_triangle = triangles[hit.primitive_index];
    const RaySurfaceMaterial material = gMaterials[hit_triangle.material];
    const RaySurfaceVertex a = gSurfaceVertices[hit_triangle.vertices.x];
    const RaySurfaceVertex b = gSurfaceVertices[hit_triangle.vertices.y];
    const RaySurfaceVertex c = gSurfaceVertices[hit_triangle.vertices.z];
    const float3 weights = getRayHitWeights(hit);

    shading_normal = geometric_normal;
    if (need_normal)
    {
        const float3 local = a.normal * weights.x + b.normal * weights.y + c.normal * weights.z;
        shading_normal = transformHitNormal(material, local, geometric_normal);
    }
    const bool map_normal = need_normal && material.normal_texture != 0 && !isUnlitMaterial(material.flags);
    float3 base_color = material.base_color_factor * (a.color * weights.x + b.color * weights.y + c.color * weights.z);
    float metallic = material.metallic_factor;
    float roughness = material.roughness_factor;
    float4 specular = 0.0;
    if ((material.flags & kMaterialFlagSpecularGlossiness) != 0)
    {
        const uint3 shifts = kMaterialSpecularFactorShift + uint3(0, 8, 16);
        specular = float4(float3((material.flags >> shifts) & 255u) / 255.0, 1.0);
    }
    if (material.base_color_texture != 0 || material.material_texture != 0 || map_normal)
    {
        // Gradients of the two non-origin barycentric coordinates on the world-space triangle.
        const float3 area_normal = cross(ab, ac);
        const float inverse_area_squared = rcp(max(dot(area_normal, area_normal), 1e-20));
        const float3 gradient_b = cross(ac, area_normal) * inverse_area_squared;
        const float3 gradient_c = cross(area_normal, ab) * inverse_area_squared;
        if (map_normal)
        {
            shading_normal = mapHitNormal(material, a, b, c, weights, shading_normal, geometric_normal, ab, ac,
                gradient_b, gradient_c, log_footprint);
        }
        if (material.base_color_texture != 0)
        {
            const float2 uv = a.base_uv * weights.x + b.base_uv * weights.y + c.base_uv * weights.z;
            const Texture2D<float4> texture_source = gMaterialTextures[NonUniformResourceIndex(material.base_color_texture)];
            const float mip = getHitMaterialMip(texture_source, b.base_uv - a.base_uv, c.base_uv - a.base_uv,
                gradient_b, gradient_c, log_footprint);
            // The same sRGB view and trilinear samplers are used by the G-buffer.
            if ((material.flags & kMaterialFlagClampBaseColorU) != 0)
            {
                base_color *= texture_source.SampleLevel(gLinearClampUSampler, uv, mip).rgb;
            }
            else
            {
                base_color *= texture_source.SampleLevel(gLinearWrapSampler, uv, mip).rgb;
            }
        }

        if (material.material_texture != 0 && !isUnlitMaterial(material.flags))
        {
            const float2 uv = a.material_uv * weights.x + b.material_uv * weights.y + c.material_uv * weights.z;
            const Texture2D<float4> texture_source = gMaterialTextures[NonUniformResourceIndex(material.material_texture)];
            const float mip = getHitMaterialMip(texture_source, b.material_uv - a.material_uv, c.material_uv - a.material_uv,
                gradient_b, gradient_c, log_footprint);
            const float4 surface = texture_source.SampleLevel(gLinearWrapSampler, uv, mip);
            if (specular.a > 0.0)
            {
                roughness = 1.0 - surface.a * (1.0 - roughness);
                specular.rgb *= surface.rgb;
            }
            else
            {
                roughness *= surface.g;
                metallic *= surface.b;
            }
        }
    }
#ifdef BOREAL_RAY_MESH_DECALS
    // Resolve the receiver once before deriving F0, diffuse reflectance and continuation weights.
    if (!isUnlitMaterial(material.flags))
    {
        const MeshDecalFootprint footprint = { log_footprint };
        const float4 layer = evaluateMeshDecals(position, geometric_normal, footprint);
        base_color = layer.rgb + (1.0 - layer.a) * base_color;
    }
#endif
    return decodeHitMaterial(base_color, metallic, roughness, specular);
}

#endif
