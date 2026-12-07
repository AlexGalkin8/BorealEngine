#ifndef BOREAL_HEMISPHERE_SAMPLING_HLSLI
#define BOREAL_HEMISPHERE_SAMPLING_HLSLI

void buildOrthonormalBasis(float3 normal, out float3 tangent, out float3 bitangent)
{
    const float3 axis = abs(normal.y) < 0.99 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
    tangent = normalize(cross(axis, normal));
    bitangent = cross(normal, tangent);
}

#endif
