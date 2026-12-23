#include "geometry/culling/gpu_mesh_culling.hlsli"
#include "geometry/indexed_geometry_draw.hlsli"

StructuredBuffer<IndexedGeometryDraw> gTemplates : register(t0);
Buffer<uint> gCulledArguments : register(t1);
RWStructuredBuffer<IndexedGeometryDraw> gDraws : register(u0);

cbuffer DrawCommandConstants : register(b0)
{
    uint gRecordCount;
}

[numthreads(kGroupSize, 1, 1)]
void computeShader(uint3 dispatch_id : SV_DispatchThreadID)
{
    const uint record_index = dispatch_id.x;
    if (record_index >= gRecordCount)
    {
        return;
    }

    IndexedGeometryDraw record = gTemplates[record_index];
    // The header contains the number of records in this PSO range.
    if (record.instance_count != 0xffffffffu)
    {
        const uint argument_offset = record.instance_count * kArgumentWords;
        record.index_count = gCulledArguments[argument_offset];
        record.instance_count = gCulledArguments[argument_offset + 1];
        record.first_index = gCulledArguments[argument_offset + 2];
    }
    gDraws[record_index] = record;
}
