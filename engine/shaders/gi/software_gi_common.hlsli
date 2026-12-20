#ifndef BOREAL_SOFTWARE_GI_COMMON_HLSLI
#define BOREAL_SOFTWARE_GI_COMMON_HLSLI

#include "hemisphere_sampling.hlsli"
#include "shader_constants.hlsli"

static const uint kSoftwareGiGridSize = 6;
static const float kSoftwareGiRayBias = 0.006;
static const float kSoftwareSpecularSsrMinConfidence = 0.95;
static const uint kSoftwareGiMiss = 0xffffffff;
static const uint kSoftwareGiCsmFallback = 0xfffffffe;
static const uint kSoftwareGiCsmUnused = 0xfffffffd;

struct SoftwareGiRay
{
    float3 origin;
    float min_t;
    float3 direction;
    float max_t;
};

struct SoftwareGiHit
{
    float2 uv;
    uint instance;
    uint primitive_index;
};

struct SoftwareGiBouncePath
{
    float3 throughput;
    float3 radiance;
};

float getSoftwareGiReflectionFootprint(float material_roughness, float hit_distance)
{
    return hit_distance * material_roughness * material_roughness;
}

struct SoftwareGiScreenHit
{
    uint pixel;
    float distance;
};

struct SoftwareGiSurfaceTriangle
{
    uint3 vertices;
    uint material;
};

struct SoftwareGiSurfaceMaterial
{
    float3 base_color_factor;
    float metallic_factor;
    uint base_color_texture;
    uint metallic_texture;
    uint flags;
    float3 normal_x;
    float3 normal_y;
    float3 normal_z;
};

struct SoftwareGiSurfaceVertex
{
    float2 base_uv;
    float2 metallic_uv;
    float3 color;
    float3 normal;
};

float3 correctSoftwareGiShadingNormal(float3 normal, float3 geometric_normal)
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

SoftwareGiRay generateSoftwareGiDiffuseRay(float3 origin, float3 shading_normal, float3 geometric_normal,
    float2 sample_position, float min_t, float max_t)
{
    float3 tangent, bitangent;
    buildOrthonormalBasis(shading_normal, tangent, bitangent);
    float sine, cosine;
    sincos(2.0 * kPi * sample_position.y, sine, cosine);
    const float radius_squared = saturate(sample_position.x);
    const float3 direction = sqrt(1.0 - radius_squared) * shading_normal + sqrt(radius_squared) * (cosine * tangent + sine * bitangent);
    // The sampling PDF follows the shading normal; the geometric hemisphere prevents rays entering the mesh.
    const SoftwareGiRay ray = { origin, min_t, direction, dot(direction, geometric_normal) > 0.0 ? max_t : 0.0 };
    return ray;
}

void getSoftwareGiHitSurface(StructuredBuffer<float3> vertices, SoftwareGiHit hit, out float3 position, out float3 normal,
    out float3 ab, out float3 ac)
{
    const uint i = 3 * hit.primitive_index;
    const float3 a = vertices[i];
    ab = vertices[i + 1] - a;
    ac = vertices[i + 2] - a;
    position = a + hit.uv.x * ab + hit.uv.y * ac;
    normal = normalize(cross(ab, ac));
}

void getSoftwareGiHitSurface(StructuredBuffer<float3> vertices, SoftwareGiHit hit, out float3 position, out float3 normal)
{
    float3 ab, ac;
    getSoftwareGiHitSurface(vertices, hit, position, normal, ab, ac);
}

float3 getSoftwareGiHitShadingNormal(StructuredBuffer<SoftwareGiSurfaceTriangle> triangles,
    StructuredBuffer<SoftwareGiSurfaceMaterial> materials, StructuredBuffer<SoftwareGiSurfaceVertex> vertices,
    SoftwareGiHit hit, float3 geometric_normal)
{
    const SoftwareGiSurfaceTriangle hit_triangle = triangles[hit.primitive_index];
    const SoftwareGiSurfaceMaterial material = materials[hit_triangle.material];
    const float3 weights = float3(1.0 - hit.uv.x - hit.uv.y, hit.uv);
    const float3 local_normal = vertices[hit_triangle.vertices.x].normal * weights.x +
        vertices[hit_triangle.vertices.y].normal * weights.y + vertices[hit_triangle.vertices.z].normal * weights.z;
    // Interpolate in mesh space, then apply the same signed cofactors as rasterized mesh normals.
    const float3 world_normal = local_normal.x * material.normal_x + local_normal.y * material.normal_y +
        local_normal.z * material.normal_z;
    return correctSoftwareGiShadingNormal(world_normal, geometric_normal);
}

struct SoftwareGiProbe
{
    float4 irradiance[6];
    float2 distance_moments[6];
};

uint getSoftwareGiProbeIndex(uint3 cell)
{
    return cell.x + kSoftwareGiGridSize * (cell.y + kSoftwareGiGridSize * cell.z);
}

uint3 getSoftwareGiProbeCell(uint index)
{
    return uint3(index % kSoftwareGiGridSize, index / kSoftwareGiGridSize % kSoftwareGiGridSize,
        index / (kSoftwareGiGridSize * kSoftwareGiGridSize));
}

float3 softwareGiDominantDirectionWeights(float3 direction)
{
    return direction * direction;
}

uint3 getSoftwareGiLobes(float3 direction)
{
    return uint3(direction.x < 0.0 ? 1 : 0, direction.y < 0.0 ? 3 : 2, direction.z < 0.0 ? 5 : 4);
}

#endif
