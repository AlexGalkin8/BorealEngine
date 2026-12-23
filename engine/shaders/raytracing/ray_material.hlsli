#ifndef BOREAL_RAY_MATERIAL_HLSLI
#define BOREAL_RAY_MATERIAL_HLSLI

#include "raytracing/ray_surface.hlsli"
#define BOREAL_MESH_MATERIAL_NO_BINDINGS
#include "geometry/mesh_material.hlsli"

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

float3 getHitDiffuseReflectance(StructuredBuffer<RaySurfaceTriangle> triangles, RayTracingHit hit,
    float3 ab, float3 ac, float log_footprint)
{
    const RaySurfaceTriangle hit_triangle = triangles[hit.primitive_index];
    const RaySurfaceMaterial material = gMaterials[hit_triangle.material];
    const RaySurfaceVertex a = gSurfaceVertices[hit_triangle.vertices.x];
    const RaySurfaceVertex b = gSurfaceVertices[hit_triangle.vertices.y];
    const RaySurfaceVertex c = gSurfaceVertices[hit_triangle.vertices.z];
    const float3 weights = getRayHitWeights(hit);

    float3 base_color = material.base_color_factor * (a.color * weights.x + b.color * weights.y + c.color * weights.z);
    float metallic = material.metallic_factor;
    if (material.base_color_texture == 0 && material.metallic_texture == 0)
    {
        return base_color * ((1.0 - saturate(metallic)) * 0.96);
    }

    // Gradients of the two non-origin barycentric coordinates on the world-space triangle.
    const float3 area_normal = cross(ab, ac);
    const float inverse_area_squared = rcp(max(dot(area_normal, area_normal), 1e-20));
    const float3 gradient_b = cross(ac, area_normal) * inverse_area_squared;
    const float3 gradient_c = cross(area_normal, ab) * inverse_area_squared;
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

    if (material.metallic_texture != 0)
    {
        const float2 uv = a.metallic_uv * weights.x + b.metallic_uv * weights.y + c.metallic_uv * weights.z;
        const Texture2D<float4> texture_source = gMaterialTextures[NonUniformResourceIndex(material.metallic_texture)];
        const float mip = getHitMaterialMip(texture_source, b.metallic_uv - a.metallic_uv, c.metallic_uv - a.metallic_uv,
            gradient_b, gradient_c, log_footprint);
        metallic *= texture_source.SampleLevel(gLinearWrapSampler, uv, mip).b;
    }
    return base_color * ((1.0 - saturate(metallic)) * 0.96);
}

#endif
