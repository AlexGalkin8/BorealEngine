#include "gi/diffuse_sky_sampling.hlsli"
#include "hemisphere_sampling.hlsli"

#ifdef SOFTWARE_GI_GENERATE_SKY_RAYS
StructuredBuffer<SoftwareGiRay> gPrimaryRays : register(t0);
StructuredBuffer<SoftwareGiHit> gPrimaryHits : register(t1);
StructuredBuffer<float3> gVertices : register(t2);
RWStructuredBuffer<SoftwareGiRay> gSkyRays : register(u0);
#else
StructuredBuffer<SoftwareGiRay> gSkyRays : register(t0);
StructuredBuffer<uint> gSkyHits : register(t1);
Texture2D<float4> gEnvironment : register(t2);
RWStructuredBuffer<float4> gSkyIrradiance : register(u0);
#endif

cbuffer SoftwareGiSky : register(b0)
{
    uint gPixelCount;
    uint gRayCount;
    uint gPrimarySampleOffset;
    uint gSkySample;
    uint gSkySampleCount;
    float gTraceDistance;
    uint gBounceIndex;
}

[numthreads(64, 1, 1)]
void computeShader(uint3 id : SV_DispatchThreadID)
{
    const uint index = id.x;
    if (index >= gRayCount)
    {
        return;
    }

#ifdef SOFTWARE_GI_GENERATE_SKY_RAYS
    const SoftwareGiRay primary = gPrimaryRays[index];
    const SoftwareGiHit hit = gPrimaryHits[index];
    SoftwareGiRay sky = { float3(0.0, 0.0, 0.0), 0.0, float3(0.0, 1.0, 0.0), 0.0 };
    if (primary.max_t > 0.0 && hit.instance != kSoftwareGiMiss)
    {
        float3 position, normal;
        getSoftwareGiHitSurface(gVertices, hit, position, normal);
        if (dot(normal, primary.direction) < 0.0)
        {
            const uint pixel = index % gPixelCount;
            const uint primary_sample = gPrimarySampleOffset + index / gPixelCount;
            // Preserve the first hit's sequence and decorrelate sky rays at later hits.
            uint hash = (pixel * 1597334677u) ^ (primary_sample * 3812015801u) ^ (gSkySample * 2798796415u) ^
                (gBounceIndex * 277803737u);
            hash = (hash ^ (hash >> 16)) * 2246822519u;
            hash ^= hash >> 13;
            const float2 random = (float2(hash & 65535u, hash >> 16) + 0.5) / 65536.0;
            const float radius_squared = (float(gSkySample) + random.x) / float(gSkySampleCount);
            float3 tangent, bitangent;
            buildOrthonormalBasis(normal, tangent, bitangent);
            sky.origin = position + normal * kSoftwareGiRayBias;
            sky.direction = sampleDiffuseSkyDirection(normal, tangent, bitangent, radius_squared, 2.0 * kPi * random.y);
            sky.min_t = kSoftwareGiRayBias;
            sky.max_t = gTraceDistance;
        }
    }
    gSkyRays[index] = sky;
#else
    const float3 sky = sampleUnoccludedSky(gEnvironment, gSkyRays[index], gSkyHits[index]) / float(gSkySampleCount);
    const float3 accumulated = gSkySample == 0 ? 0.0 : gSkyIrradiance[index].rgb;
    gSkyIrradiance[index] = float4(accumulated + sky, 0.0);
#endif
}
