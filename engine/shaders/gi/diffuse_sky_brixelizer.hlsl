#include "environment_sampling.hlsli"
#include "hemisphere_sampling.hlsli"
#include "normal_encoding.hlsli"
#include "space_transform.hlsli"

#define FFX_GPU 1
#define FFX_HLSL 1
#define FFX_WAVE 1
#define FFX_BRIXELIZER_TRAVERSAL_EPS (0.5f / 8.0f)
#include "FidelityFX/gpu/brixelizer/ffx_brixelizer_trace_ops.h"

Texture2D<float> gDepth : register(t0);
Texture2D<float4> gWorldNormal : register(t1);
Texture2D<float2> gGeometricNormal : register(t2);
Texture2D<float4> gEnvironment : register(t3);
Texture3D<float> gAtlas : register(t4);
StructuredBuffer<uint> gBricks : register(t5);
StructuredBuffer<uint> gTrees[6] : register(t6);
StructuredBuffer<uint> gBrickMaps[6] : register(t12);
RWTexture2D<float4> gSkyIrradiance : register(u0);
ConstantBuffer<FfxBrixelizerContextInfo> gContext : register(b1);
cbuffer SkyConstants : register(b0)
{
    float4x4 gInverseViewProjection;
    float gTraceDistance;
    uint gRaysPerPixel;
};

float3 LoadCascadeAABBTreesFloat3(uint id, uint index)
{
    const uint tree = NonUniformResourceIndex(id);
    return asfloat(uint3(gTrees[tree][index], gTrees[tree][index + 1], gTrees[tree][index + 2]));
}
uint LoadCascadeAABBTreesUInt(uint id, uint index) { return gTrees[NonUniformResourceIndex(id)][index]; }
uint LoadBricksAABB(uint index) { return gBricks[index]; }
FfxBrixelizerCascadeInfo GetCascadeInfo(uint id) { return gContext.cascades[id]; }
float SampleSDFAtlas(float3 uvw) { return gAtlas.SampleLevel(gLinearClampSampler, uvw, 0.0); }
uint LoadCascadeBrickMapArrayUniform(uint id, uint index)
{
    return gBrickMaps[NonUniformResourceIndex(id)][index];
}

[numthreads(8, 8, 1)]
void computeShader(uint2 pixel : SV_DispatchThreadID)
{
    uint2 dimensions;
    gDepth.GetDimensions(dimensions.x, dimensions.y);
    if (any(pixel >= dimensions))
    {
        return;
    }
    const int3 texel = int3(pixel, 0);
    const float depth = gDepth.Load(texel);
    const float3 world_normal = gWorldNormal.Load(texel).xyz;
    if (depth >= 1.0 || dot(world_normal, world_normal) == 0.0)
    {
        gSkyIrradiance[pixel] = 0.0;
        return;
    }

    const float3 geometric_normal = decodeOctahedralNormal(gGeometricNormal.Load(texel));
    const float3 world_position = reconstructWorldPosition(getPixelCenter(int2(pixel)), depth, dimensions, gInverseViewProjection);
    // The intersection threshold is expressed in brick units. Bias the receiver by its local SDF resolution.
    float origin_bias = 0.015;
    [unroll]
    for (uint cascade = 0; cascade < 6; ++cascade)
    {
        const FfxBrixelizerCascadeInfo info = gContext.cascades[cascade];
        if (info.is_enabled && all(world_position > info.grid_min) && all(world_position < info.grid_max))
        {
            origin_bias = max(origin_bias, 0.16 * info.voxel_size);
            break;
        }
    }
    const float3 origin = world_position + geometric_normal * origin_bias;
    float3 tangent, bitangent;
    // Sample visibility around the mesh normal so texture detail stays in diffuse shading.
    buildOrthonormalBasis(geometric_normal, tangent, bitangent);
    float3 visible = 0.0;
    const float inverse_ray_count = rcp(float(gRaysPerPixel));
    // Start at the hemisphere pole so a small sample set can see narrow openings overhead.
    [loop]
    for (uint sample_index = 0; sample_index < gRaysPerPixel; ++sample_index)
    {
        const float radius_squared = sample_index * inverse_ray_count;
        const float angle = 2.0 * kPi * (float(reversebits(sample_index)) * (1.0 / 4294967296.0) + 0.25 * inverse_ray_count);
        const float3 direction = sqrt(radius_squared) * (cos(angle) * tangent + sin(angle) * bitangent) +
            sqrt(1.0 - radius_squared) * geometric_normal;
        if (dot(direction, geometric_normal) > 0.0)
        {
            FfxBrixelizerRayDesc ray = { 0, 5, 0.001, gTraceDistance, origin, direction };
            FfxBrixelizerHit hit;
            if (!FfxBrixelizerTraverse(ray, hit))
            {
                visible += max(sampleEquirectangular(gEnvironment, direction), 0.0);
            }
        }
    }
    // Occluded directions contribute zero to the cosine-weighted irradiance integral.
    gSkyIrradiance[pixel] = float4(visible * inverse_ray_count, 0.0);
}
