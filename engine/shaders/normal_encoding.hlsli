#ifndef BOREAL_NORMAL_ENCODING_HLSLI
#define BOREAL_NORMAL_ENCODING_HLSLI

float2 normalEncodingSign(float2 value)
{
    return float2(value.x >= 0.0 ? 1.0 : -1.0, value.y >= 0.0 ? 1.0 : -1.0);
}

// Octahedral encoding stores the world-space face normal in two signed channels.
float2 encodeOctahedralNormal(float3 normal)
{
    const float3 oct = normal / (abs(normal.x) + abs(normal.y) + abs(normal.z));
    return oct.z >= 0.0 ? oct.xy : (1.0 - abs(oct.yx)) * normalEncodingSign(oct.xy);
}

float3 decodeOctahedralNormal(float2 encoded)
{
    float3 normal = float3(encoded, 1.0 - abs(encoded.x) - abs(encoded.y));
    normal.xy -= normalEncodingSign(normal.xy) * max(-normal.z, 0.0);
    return normalize(normal);
}

#endif
