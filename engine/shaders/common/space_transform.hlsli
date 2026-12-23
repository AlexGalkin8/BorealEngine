#ifndef BOREAL_SPACE_TRANSFORM_HLSLI
#define BOREAL_SPACE_TRANSFORM_HLSLI

// Divide by w to recover NDC coordinates in the space represented by the input.
float3 perspectiveDivide(float4 position)
{
    return position.xyz / position.w;
}

// Screen UVs have a top-left origin.
float2 ndcToUv(float2 ndc)
{
    return ndc * float2(0.5, -0.5) + 0.5;
}

float2 uvToNdc(float2 uv)
{
    return uv * float2(2.0, -2.0) + float2(-1.0, 1.0);
}

// Convert integer pixel coordinates to a pixel-space position at the center.
float2 getPixelCenter(int2 pixel)
{
    return float2(pixel) + 0.5;
}

uint2 getTraceReceiverPixel(uint2 trace_pixel, uint2 trace_size, uint2 full_size)
{
    const float2 scale = float2(full_size) / float2(trace_size);
    return min(uint2((float2(trace_pixel) + 0.5) * scale), full_size - 1);
}


// Recover view-space Z from standard D3D perspective depth (near = 0, far = 1).
float linearizeDepth(float depth, float near_plane, float far_plane)
{
    return near_plane * far_plane / (near_plane + (1.0 - depth) * (far_plane - near_plane));
}

// SV_Position uses pixel centers and a top-left origin. D3D depth is already in [0, 1].
float3 reconstructWorldPosition(float2 pixel_center, float depth, float2 target_size, float4x4 inverse_view_projection)
{
    const float2 uv = pixel_center / target_size;
    const float2 ndc = uvToNdc(uv);
    const float4 world = mul(inverse_view_projection, float4(ndc, depth, 1.0));
    return perspectiveDivide(world);
}

#endif
