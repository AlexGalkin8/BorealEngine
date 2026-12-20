#include "gi/software_gi_common.hlsli"

cbuffer SurfaceUpdate : register(b0)
{
    float4 gWorldRow0;
    float4 gWorldRow1;
    float4 gWorldRow2;
    uint gFirstTriangle;
    uint gTriangleCount;
    uint gVertexStride;
    uint gSurfaceOffset;
    uint gDispatchOffset;
};

ByteAddressBuffer gMeshVertices : register(t0);
StructuredBuffer<SoftwareGiSurfaceTriangle> gTriangles : register(t1);
RWStructuredBuffer<float3> gWorldVertices : register(u0);
RWStructuredBuffer<SoftwareGiSurfaceMaterial> gMaterials : register(u1);

[numthreads(64, 1, 1)]
void computeShader(uint3 thread_id : SV_DispatchThreadID)
{
    const uint local_triangle = gDispatchOffset + thread_id.x;
    if (local_triangle >= gTriangleCount)
    {
        return;
    }

    const uint primitive = gFirstTriangle + local_triangle;
    const SoftwareGiSurfaceTriangle face = gTriangles[primitive];
    const float3 x = float3(gWorldRow0.x, gWorldRow1.x, gWorldRow2.x);
    const float3 y = float3(gWorldRow0.y, gWorldRow1.y, gWorldRow2.y);
    const float3 z = float3(gWorldRow0.z, gWorldRow1.z, gWorldRow2.z);
    const float3 translation = float3(gWorldRow0.w, gWorldRow1.w, gWorldRow2.w);

    // The hit table already accounts for filtered primitives, the selected LOD and mirrored winding.
    [unroll]
    for (uint corner = 0; corner < 3; ++corner)
    {
        const uint vertex = face.vertices[corner] - gSurfaceOffset;
        const float3 position = asfloat(gMeshVertices.Load3(vertex * gVertexStride));
        precise float3 world = x * position.x + y * position.y + z * position.z + translation;
        gWorldVertices[3 * primitive + corner] = world;
    }

    // Each draw owns one material record. Match the signed inverse-transpose cofactors in the full scene build.
    if (local_triangle == 0)
    {
        const float3 normal_x = cross(y, z);
        const float world_sign = sign(dot(x, normal_x));
        gMaterials[face.material].normal_x = normal_x * world_sign;
        gMaterials[face.material].normal_y = cross(z, x) * world_sign;
        gMaterials[face.material].normal_z = cross(x, y) * world_sign;
    }
}
