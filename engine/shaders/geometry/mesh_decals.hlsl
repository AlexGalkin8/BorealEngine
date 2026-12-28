#include "common/fullscreen_triangle.hlsli"
#include "common/normal_encoding.hlsli"
#include "geometry/mesh_decal_query.hlsli"

Texture2D<float> gDepth : register(t0);
Texture2D<float4> gGeometricNormal : register(t1);
Texture2D<float4> gEmissive : register(t2);

ConstantBuffer<MeshDecalConstants> gDecals : register(b0);

// Project a one-pixel step at the same depth onto the receiver's tangent plane.
// Screen derivatives across silhouettes would select a much coarser mip.
float3 receiverStep(float3 delta, float3 view_ray, float3 normal)
{
    const float3 adjacent = view_ray + delta;
    const float facing = dot(adjacent, normal);
    return abs(facing) > 1e-5 ? delta - adjacent * (dot(delta, normal) / facing) : delta;
}

float4 pixelShader(float4 position : SV_POSITION) : SV_TARGET
{
    const int3 pixel = int3(position.xy, 0);
    const float depth = gDepth.Load(pixel);
    if (depth >= 1.0 || gEmissive.Load(pixel).a < 0.0) discard;

    uint width, height;
    gDepth.GetDimensions(width, height);
    const float2 size = float2(width, height);
    const float3 p = reconstructWorldPosition(position.xy, depth, size, gDecals.inverse_view_projection);
    const float3 normal = decodeOctahedralNormal(gGeometricNormal.Load(pixel).xy);
    const float3 dx = reconstructWorldPosition(position.xy + float2(1, 0), depth, size, gDecals.inverse_view_projection) - p;
    const float3 dy = reconstructWorldPosition(position.xy + float2(0, 1), depth, size, gDecals.inverse_view_projection) - p;
    const float3 view_ray = p - gDecals.eye;
    const MeshDecalFootprint footprint = { receiverStep(dx, view_ray, normal), receiverStep(dy, view_ray, normal) };
    const float4 layer = evaluateMeshDecals(p, normal, footprint);
    if (layer.a <= 0.0) discard;
    // kAlphaRgb expects straight RGB and preserves G-buffer coverage.
    return float4(layer.rgb / layer.a, layer.a);
}
