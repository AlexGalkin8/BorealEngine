#ifndef BOREAL_MESH_DECAL_QUERY_HLSLI
#define BOREAL_MESH_DECAL_QUERY_HLSLI

#include "shared/mesh_decals.hlsli"
#include "shared/material.hlsli"
#include "common/static_samplers.hlsli"

// Keep the entire table independent of the receiver's material descriptors.
ConstantBuffer<MeshDecalGridConstants> gDecalGrid : register(b0, space4);
StructuredBuffer<MeshDecalCell> gDecalCells : register(t0, space4);
StructuredBuffer<uint> gDecalReferences : register(t1, space4);
StructuredBuffer<MeshDecalTriangle> gDecalTriangles : register(t2, space4);
Texture2D<float4> gDecalTextures[] : register(t3, space4);

struct MeshDecalFootprint
{
#ifdef BOREAL_RAY_MESH_DECALS
    float log_width;
#else
    float3 dx;
    float3 dy;
#endif
};

uint2 findDecalRange(float3 p, uint mask)
{
    const uint3 key = asuint(int3(floor(p * kDecalCellsPerMeter)));
    uint slot = meshDecalHash(key.x, key.y, key.z) & mask;
    [loop]
    for (uint i = 0; i <= mask; ++i)
    {
        const MeshDecalCell cell = gDecalCells[slot];
        if (cell.count == 0) break;
        if (all(key == uint3(cell.x, cell.y, cell.z)))
        {
            if (cell.count != kDecalSubgrid) return uint2(cell.first, cell.count);

            // The low bits of the fine cell index also work across negative world coordinates.
            const uint side = kDecalSubdivisions;
            const uint3 sub = asuint(int3(floor(p * (kDecalCellsPerMeter * side)))) & (side - 1u);
            const uint index = cell.first + sub.x + side * (sub.y + side * sub.z);
            const uint begin = gDecalReferences[index];
            return uint2(begin, gDecalReferences[index + 1] - begin);
        }
        slot = (slot + 1) & mask;
    }
    return 0;
}

void blendMeshDecal(inout float4 result, uint id, float2 weights, MeshDecalFootprint footprint)
{
    const MeshDecalTriangle tri = gDecalTriangles[id];
    const float2 uv = tri.uv + tri.uv_b * weights.x + tri.uv_c * weights.y;
    const Texture2D<float4> image = gDecalTextures[NonUniformResourceIndex(tri.texture_index)];
#ifdef BOREAL_RAY_MESH_DECALS
    // Project the ray cone through the decal UVs, independent of the receiver's texel density.
    const float mip = getHitMaterialMip(image, tri.uv_b, tri.uv_c, tri.gradient_b, tri.gradient_c, footprint.log_width);
    const float4 texel = (tri.flags & kMaterialFlagClampBaseColorU) != 0
        ? image.SampleLevel(gLinearClampUSampler, uv, mip) : image.SampleLevel(gLinearWrapSampler, uv, mip);
#else
    const float2 du = tri.uv_b * dot(footprint.dx, tri.gradient_b) + tri.uv_c * dot(footprint.dx, tri.gradient_c);
    const float2 dv = tri.uv_b * dot(footprint.dy, tri.gradient_b) + tri.uv_c * dot(footprint.dy, tri.gradient_c);
    const float4 texel = (tri.flags & kMaterialFlagClampBaseColorU) != 0
        ? image.SampleGrad(gLinearClampUSampler, uv, du, dv) : image.SampleGrad(gLinearWrapSampler, uv, du, dv);
#endif
    const float4 color = texel * (tri.color_a * (1.0 - weights.x - weights.y) + tri.color_b * weights.x + tri.color_c * weights.y);
    result = lerp(result, float4(color.rgb, 1.0), saturate(color.a));
}

// Lists are sorted by layer and triangle ID. Resolve a single projection per mesh binding,
// including shared edges, then composite independent bindings in scene order.
float4 evaluateMeshDecals(float3 p, float3 normal, MeshDecalFootprint footprint)
{
    const uint large_count = gDecalGrid.large_count;
    const uint2 range = findDecalRange(p, gDecalGrid.cell_mask);
    const uint end = range.x + range.y;
    uint local = range.x;
    uint large = 0;
    uint layer = 0;
    uint winner = 0xffffffffu;
    float nearest = kDecalDepth + 1.0;
    float2 weights = 0;
    float4 result = 0;
    [loop]
    while (local < end || large < large_count)
    {
        uint id;
        if (large == large_count) id = gDecalReferences[local++];
        else if (local == end) id = gDecalReferences[large++];
        else if (gDecalReferences[large] < gDecalReferences[local]) id = gDecalReferences[large++];
        else id = gDecalReferences[local++];

        const MeshDecalTriangle tri = gDecalTriangles[id];
        const float3 delta = p - tri.origin;
        const float depth = -dot(delta, tri.normal);
        if (depth < -kDecalFrontTolerance || depth > kDecalDepth || dot(normal, tri.normal) < kDecalFacing) continue;
        const float2 bc = float2(dot(delta, tri.gradient_b), dot(delta, tri.gradient_c));
        if (any(bc < -kDecalBarycentricTolerance) || bc.x + bc.y > 1.0 + kDecalBarycentricTolerance) continue;
        if (winner != 0xffffffffu && layer != tri.layer)
        {
            blendMeshDecal(result, winner, weights, footprint);
            nearest = kDecalDepth + 1.0;
        }
        if (abs(depth) < nearest)
        {
            nearest = abs(depth);
            layer = tri.layer;
            winner = id;
            weights = bc;
        }
    }
    if (winner != 0xffffffffu) blendMeshDecal(result, winner, weights, footprint);
    return result;
}

#endif // BOREAL_MESH_DECAL_QUERY_HLSLI
