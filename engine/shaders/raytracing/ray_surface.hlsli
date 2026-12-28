#ifndef BOREAL_RAY_SURFACE_HLSLI
#define BOREAL_RAY_SURFACE_HLSLI

#include "raytracing/raytracing.hlsli"

struct RaySurfaceTriangle
{
    uint3 vertices;
    uint material;
};

struct RaySurfaceMaterial
{
    float3 base_color_factor;
    float metallic_factor;
    uint base_color_texture;
    uint material_texture;
    uint flags;
    float roughness_factor;
    float3 normal_x;
    float3 normal_y;
    float3 normal_z;
    uint normal_texture;
    float normal_scale;
    float3 tangent_x;
    float3 tangent_y;
    float3 tangent_z;
    float world_sign;
};

struct RaySurfaceVertex
{
    float2 base_uv;
    float2 material_uv;
    float3 color;
    float3 normal;
    float2 normal_uv;
    uint tangent;
};

float3 correctRayShadingNormal(float3 normal, float3 geometric_normal)
{
    const float length_squared = dot(normal, normal);
    if (length_squared > 1e-20 && isfinite(length_squared))
    {
        const float3 unit_normal = normal * rsqrt(length_squared);
        if (dot(unit_normal, geometric_normal) > 0.0)
        {
            return unit_normal;
        }
    }
    return geometric_normal;
}

float3 getRayHitWeights(RayTracingHit hit)
{
    return float3(1.0 - hit.uv.x - hit.uv.y, hit.uv);
}

void getRayHitSurface(StructuredBuffer<float3> vertices, RayTracingHit hit, out float3 position, out float3 normal,
    out float3 ab, out float3 ac)
{
    const uint i = 3 * hit.primitive_index;
    const float3 a = vertices[i];
    ab = vertices[i + 1] - a;
    ac = vertices[i + 2] - a;
    position = a + hit.uv.x * ab + hit.uv.y * ac;
    normal = normalize(cross(ab, ac));
}

void getRayHitSurface(StructuredBuffer<float3> vertices, RayTracingHit hit, out float3 position, out float3 normal)
{
    float3 ab, ac;
    getRayHitSurface(vertices, hit, position, normal, ab, ac);
}

bool getFrontFacingHitSurface(StructuredBuffer<float3> vertices, RayTracingRay ray, RayTracingHit hit,
    out float3 position, out float3 normal)
{
    if (ray.max_t <= 0.0 || hit.instance == kRayTracingMiss)
    {
        position = 0.0;
        normal = 0.0;
        return false;
    }
    getRayHitSurface(vertices, hit, position, normal);
    return dot(normal, ray.direction) < 0.0;
}

float3 transformHitNormal(RaySurfaceMaterial material, float3 local_normal, float3 geometric_normal)
{
    // Interpolate in mesh space, then apply the same signed cofactors as rasterized mesh normals.
    const float3 world_normal = local_normal.x * material.normal_x + local_normal.y * material.normal_y +
        local_normal.z * material.normal_z;
    return correctRayShadingNormal(world_normal, geometric_normal);
}

float3 getRayHitShadingNormal(StructuredBuffer<RaySurfaceTriangle> triangles,
    StructuredBuffer<RaySurfaceMaterial> materials, StructuredBuffer<RaySurfaceVertex> vertices,
    RayTracingHit hit, float3 geometric_normal)
{
    const RaySurfaceTriangle hit_triangle = triangles[hit.primitive_index];
    const float3 weights = getRayHitWeights(hit);
    const float3 local_normal = vertices[hit_triangle.vertices.x].normal * weights.x +
        vertices[hit_triangle.vertices.y].normal * weights.y + vertices[hit_triangle.vertices.z].normal * weights.z;
    return transformHitNormal(materials[hit_triangle.material], local_normal, geometric_normal);
}

#endif
