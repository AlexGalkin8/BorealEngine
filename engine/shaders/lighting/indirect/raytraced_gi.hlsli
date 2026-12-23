#ifndef BOREAL_RAYTRACED_GI_HLSLI
#define BOREAL_RAYTRACED_GI_HLSLI

#include "raytracing/ray_surface.hlsli"
#include "common/hemisphere_sampling.hlsli"
#include "common/shader_constants.hlsli"

static const float kRayOriginBias = 0.006;
static const float kSoftwareSpecularSsrMinConfidence = 0.95;
static const uint kSoftwareGiCsmFallback = 0xfffffffe;
static const uint kSoftwareGiCsmUnused = 0xfffffffd;

struct SoftwareGiBouncePath
{
    float3 throughput;
    float3 radiance;
};

float getReflectionFootprint(float material_roughness, float hit_distance)
{
    return hit_distance * material_roughness * material_roughness;
}

struct SoftwareGiScreenHit
{
    uint pixel;
    float distance;
};

RayTracingRay generateDiffuseRay(float3 origin, float3 shading_normal, float3 geometric_normal,
    float2 sample_position, float min_t, float max_t)
{
    float3 tangent, bitangent;
    buildOrthonormalBasis(shading_normal, tangent, bitangent);
    float sine, cosine;
    sincos(2.0 * kPi * sample_position.y, sine, cosine);
    const float radius_squared = saturate(sample_position.x);
    const float3 direction = sqrt(1.0 - radius_squared) * shading_normal + sqrt(radius_squared) * (cosine * tangent + sine * bitangent);
    // The sampling PDF follows the shading normal; the geometric hemisphere prevents rays entering the mesh.
    const RayTracingRay ray = { origin, min_t, direction, dot(direction, geometric_normal) > 0.0 ? max_t : 0.0 };
    return ray;
}

#endif
