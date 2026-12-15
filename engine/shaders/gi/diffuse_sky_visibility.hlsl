#include "environment_sampling.hlsli"
#include "gi/software_gi_common.hlsli"
#include "hemisphere_sampling.hlsli"
#include "normal_encoding.hlsli"
#include "space_transform.hlsli"

#ifdef SKY_GENERATE_RAYS
Texture2D<float> gDepth : register(t0);
Texture2D<float4> gWorldNormal : register(t1);
Texture2D<float2> gGeometricNormal : register(t2);
RWStructuredBuffer<SoftwareGiRay> gRays : register(u0);
#else
Texture2D<float4> gEnvironment : register(t0);
StructuredBuffer<SoftwareGiRay> gRays : register(t1);
StructuredBuffer<uint> gHits : register(t2);
RWTexture2D<float4> gSkyVisibility : register(u0);
#endif

cbuffer SkyVisibilityConstants : register(b0)
{
#ifdef SKY_GENERATE_RAYS
    float4x4 gInverseViewProjection;
#endif
    uint gFirstRow;
    uint gRowCount;
    uint gRaysPerPixel;
    float gTraceDistance;
}

static const float kOriginBias = 0.015;
static const float kMinDistance = 0.001;

[numthreads(8, 8, 1)]
void computeShader(uint2 receiver : SV_DispatchThreadID)
{
    uint2 dimensions;
#ifdef SKY_GENERATE_RAYS
    gDepth.GetDimensions(dimensions.x, dimensions.y);
#else
    gSkyVisibility.GetDimensions(dimensions.x, dimensions.y);
#endif
    if (receiver.x >= dimensions.x || receiver.y >= gRowCount)
    {
        return;
    }

    const uint2 pixel = uint2(receiver.x, gFirstRow + receiver.y);
    const uint pixel_index = receiver.y * dimensions.x + receiver.x;
    const uint sample_stride = dimensions.x * gRowCount;
#ifdef SKY_GENERATE_RAYS
    const int3 texel = int3(pixel, 0);
    const float depth = gDepth.Load(texel);
    const float3 world_normal = gWorldNormal.Load(texel).xyz;
    if (depth >= 1.0 || dot(world_normal, world_normal) == 0.0)
    {
        // Radeon Rays receives a fixed batch size. A zero-length ray occupies an unused slot.
        const SoftwareGiRay invalid = { float3(0.0, 0.0, 0.0), 0.0, float3(0.0, 1.0, 0.0), 0.0 };
        for (uint sample_index = 0; sample_index < gRaysPerPixel; ++sample_index)
        {
            gRays[sample_index * sample_stride + pixel_index] = invalid;
        }
        return;
    }

    const float3 normal = normalize(world_normal);
    const float3 geometric_normal = decodeOctahedralNormal(gGeometricNormal.Load(texel));
    const float3 world_position = reconstructWorldPosition(getPixelCenter(int2(pixel)), depth, dimensions, gInverseViewProjection);
    const float3 origin = world_position + geometric_normal * kOriginBias;
    float3 tangent, bitangent;
    buildOrthonormalBasis(normal, tangent, bitangent);
    const float inverse_ray_count = rcp(float(gRaysPerPixel));

    // Start at the hemisphere pole so a small sample set can see narrow openings overhead.
    for (uint sample_index = 0; sample_index < gRaysPerPixel; ++sample_index)
    {
        const float radius_squared = sample_index * inverse_ray_count;
        const float angle = 2.0 * kPi * (float(reversebits(sample_index)) * (1.0 / 4294967296.0) + 0.25 * inverse_ray_count);
        const float3 direction = sqrt(radius_squared) * (cos(angle) * tangent + sin(angle) * bitangent) +
            sqrt(1.0 - radius_squared) * normal;
        const float max_distance = dot(direction, geometric_normal) > 0.0 ? gTraceDistance : 0.0;
        const SoftwareGiRay ray = { origin, kMinDistance, direction, max_distance };
        gRays[sample_index * sample_stride + pixel_index] = ray;
    }
#else
    if (gRays[pixel_index].min_t == 0.0)
    {
        gSkyVisibility[pixel] = float4(1.0, 1.0, 1.0, 0.0);
        return;
    }

    float3 total = 0.0;
    float3 visible = 0.0;
    for (uint sample_index = 0; sample_index < gRaysPerPixel; ++sample_index)
    {
        const uint index = sample_index * sample_stride + pixel_index;
        const SoftwareGiRay ray = gRays[index];
        const float3 radiance = max(sampleEquirectangular(gEnvironment, ray.direction), 0.0);
        total += radiance;
        if (ray.max_t > 0.0 && gHits[index] == kSoftwareGiMiss)
        {
            visible += radiance;
        }
    }
    const float3 visibility = select(total > 1e-5, saturate(visible / max(total, 1e-5)), 1.0);
    gSkyVisibility[pixel] = float4(visibility, 1.0);
#endif
}
