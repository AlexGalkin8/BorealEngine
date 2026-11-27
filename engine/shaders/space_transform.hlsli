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

// SV_Position uses pixel centers and a top-left origin. D3D depth is already in [0, 1].
float3 reconstructWorldPosition(float2 pixel_center, float depth, float2 target_size, float4x4 inverse_view_projection)
{
    const float2 uv = pixel_center / target_size;
    const float2 ndc = uvToNdc(uv);
    const float4 world = mul(inverse_view_projection, float4(ndc, depth, 1.0));
    return perspectiveDivide(world);
}

#endif
