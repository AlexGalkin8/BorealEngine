#ifndef BOREAL_FULLSCREEN_TRIANGLE_HLSLI
#define BOREAL_FULLSCREEN_TRIANGLE_HLSLI

#include "common/space_transform.hlsli"

float4 vertexShader(uint vertex_id : SV_VertexID) : SV_POSITION
{
    const float2 uv = float2((vertex_id << 1) & 2, vertex_id & 2);
    return float4(uvToNdc(uv), 0.0, 1.0);
}

#endif // BOREAL_FULLSCREEN_TRIANGLE_HLSLI
