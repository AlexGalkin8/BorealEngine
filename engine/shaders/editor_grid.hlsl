static const float kGridExtent = 240.0;
static const float kMajorSpacing = 10.0;
static const float kCoplanarOffsetMeters = 0.001;
static const float3 kGridColor = float3(0.42, 0.48, 0.57);
static const float3 kAxisXColor = float3(0.85, 0.15, 0.12);
static const float3 kAxisZColor = float3(0.12, 0.38, 0.92);

cbuffer GridConstants : register(b0)
{
    float4x4 gViewProjection;
    float3 gCameraPosition;
    float gGridSpacing;
}

struct GridVertex
{
    float4 position : SV_Position;
    float2 world_xz : TEXCOORD0;
};

GridVertex vertexShader(uint vertex_id : SV_VertexID)
{
    static const float2 kCorners[] = {
        float2(-1.0, -1.0), float2(1.0, -1.0), float2(-1.0, 1.0),
        float2(-1.0, 1.0), float2(1.0, -1.0), float2(1.0, 1.0)
    };

    GridVertex output;
    output.world_xz = gCameraPosition.xz + kCorners[vertex_id] * kGridExtent;
    // Bound the coplanar offset in world space so it does not grow with distance.
    const float y = clamp(gCameraPosition.y * 0.5, -kCoplanarOffsetMeters, kCoplanarOffsetMeters);
    output.position = mul(gViewProjection, float4(output.world_xz.x, y, output.world_xz.y, 1.0));
    return output;
}

float gridCoverage(float2 world_xz, float2 footprint, float spacing, float radius)
{
    const float2 distance_to_line = abs(frac(world_xz / spacing + 0.5) - 0.5) * spacing;
    const float2 coverage = 1.0 - smoothstep(0.2, radius, distance_to_line / footprint);
    const float2 density_fade = 1.0 - smoothstep(0.2, 0.5, footprint / spacing);
    const float2 lines = coverage * density_fade;
    return max(lines.x, lines.y);
}

[earlydepthstencil]
float4 pixelShader(GridVertex input) : SV_Target
{
    const float distance = length(float3(input.world_xz.x, 0.0, input.world_xz.y) - gCameraPosition);
    const float major_fade = 1.0 - smoothstep(80.0, kGridExtent, distance);
    const float minor_fade = 1.0 - smoothstep(20.0, 100.0, distance);
    const float2 footprint = max(fwidth(input.world_xz), 1e-5);
    const float minor = gridCoverage(input.world_xz, footprint, gGridSpacing, 0.8) * minor_fade * 0.26;
    const float major = gridCoverage(input.world_xz, footprint, kMajorSpacing, 1.2) * major_fade * 0.52;
    const float2 axes = (1.0 - smoothstep(0.3, 1.6, abs(input.world_xz) / footprint)) * major_fade * 0.74;
    const float axis_alpha = max(axes.x, axes.y);
    const float alpha = max(max(minor, major), axis_alpha);
    clip(alpha - 1.0 / 255.0);

    const float3 axis_color = (kAxisZColor * axes.x + kAxisXColor * axes.y) / max(axes.x + axes.y, 1e-5);
    return float4(lerp(kGridColor, axis_color, axis_alpha / alpha), alpha);
}
