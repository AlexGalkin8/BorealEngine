#ifndef BOREAL_SSAO_SURFACE_HLSLI
#define BOREAL_SSAO_SURFACE_HLSLI

#include "common/space_transform.hlsli"
#include "lighting/ambientocclusion/ssao_constants.hlsli"

struct SsaoSurface
{
    float3 position;
    float3 normal;
    float inverse_normal_length;
};

bool loadSsaoSurface(int2 pixel, uint2 dimensions, Texture2D<float> depth_map, Texture2D<float4> normals, out SsaoSurface surface)
{
    const int3 coordinates = int3(pixel, 0);
    const float depth = depth_map.Load(coordinates);
    const float3 normal = normals.Load(coordinates).xyz;
    const float normal_length_squared = dot(normal, normal);
    if (depth >= 1.0 || normal_length_squared <= 0.0)
    {
        surface = (SsaoSurface)0;
        return false;
    }

    surface.position = reconstructWorldPosition(getPixelCenter(pixel), depth, dimensions, gInverseViewProjection);
    surface.normal = normal;
    surface.inverse_normal_length = rsqrt(normal_length_squared);
    return true;
}

#endif // BOREAL_SSAO_SURFACE_HLSLI
