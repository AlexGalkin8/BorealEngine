#include "gi/software_gi_common.hlsli"

struct InstanceHitRemap
{
    uint first_triangle;
    uint triangle_count;
    uint mirrored;
    uint uses_primitive_remap;
};

StructuredBuffer<InstanceHitRemap> gInstanceRemap : register(t0);
StructuredBuffer<uint> gPrimitiveRemap : register(t1);
RWStructuredBuffer<SoftwareGiHit> gHits : register(u0);

cbuffer RaySceneConstants : register(b0)
{
    uint gRayCount;
    uint gInstanceCount;
    uint gPrimitiveRemapCount;
}

[numthreads(64, 1, 1)]
void computeShader(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gRayCount) return;
    SoftwareGiHit hit = gHits[id.x];
    if (hit.instance == kSoftwareGiMiss) return;
    if (hit.instance >= gInstanceCount)
    {
        gHits[id.x].instance = kSoftwareGiMiss;
        return;
    }
    const InstanceHitRemap remap = gInstanceRemap[hit.instance];
    if (hit.primitive_index >= remap.triangle_count)
    {
        gHits[id.x].instance = kSoftwareGiMiss;
        return;
    }
    // Existing surface buffers use global triangle indices and reverse mirrored triangle winding.
    const uint primitive = remap.first_triangle + hit.primitive_index;
    if (remap.uses_primitive_remap != 0)
    {
        if (primitive >= gPrimitiveRemapCount)
        {
            gHits[id.x].instance = kSoftwareGiMiss;
            return;
        }
        hit.primitive_index = gPrimitiveRemap[primitive];
    }
    else
    {
        hit.primitive_index = primitive;
    }
    if (remap.mirrored != 0) hit.uv = hit.uv.yx;
    hit.instance = 0;
    gHits[id.x] = hit;
}
