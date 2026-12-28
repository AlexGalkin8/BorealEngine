#ifndef BOREAL_GGX_SAMPLING_HLSLI
#define BOREAL_GGX_SAMPLING_HLSLI

#include "lighting/brdf.hlsli"

// Sample the visible GGX normals in tangent space, then transform the half vector back to world space.
float3 sampleVisibleGgxNormal(float3 view, float alpha, float2 random)
{
    const float3 stretched_view = normalize(float3(alpha * view.xy, max(view.z, kMinSpecularNdotV)));
    const float tangent_length_squared = dot(stretched_view.xy, stretched_view.xy);
    const float3 tangent = tangent_length_squared > 0.0
        ? float3(-stretched_view.y, stretched_view.x, 0.0) * rsqrt(tangent_length_squared)
        : float3(1.0, 0.0, 0.0);
    const float3 bitangent = cross(stretched_view, tangent);
    const float radius = sqrt(random.x);
    float sine, cosine;
    sincos(2.0 * kPi * random.y, sine, cosine);
    const float x = radius * cosine;
    const float y = lerp(sqrt(max(0.0, 1.0 - x * x)), radius * sine, 0.5 * (1.0 + stretched_view.z));
    const float3 stretched_normal = x * tangent + y * bitangent + sqrt(max(0.0, 1.0 - x * x - y * y)) * stretched_view;
    return normalize(float3(alpha * stretched_normal.xy, max(0.0, stretched_normal.z)));
}

#endif // BOREAL_GGX_SAMPLING_HLSLI
