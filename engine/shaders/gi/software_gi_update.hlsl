#include "gi/software_gi_common.hlsli"
#include "shader_constants.hlsli"

StructuredBuffer<SoftwareGiRay> gRays : register(t0);
StructuredBuffer<SoftwareGiHit> gHits : register(t1);
StructuredBuffer<float3> gVertices : register(t2);
StructuredBuffer<float3> gDiffuse : register(t3);

#ifdef SOFTWARE_GI_SHADOW_RAYS
RWStructuredBuffer<SoftwareGiRay> gShadowRays : register(u0);
#elif defined(SOFTWARE_GI_PIXEL_RADIANCE)
StructuredBuffer<uint> gOccluded : register(t4);
RWStructuredBuffer<float4> gRadiance : register(u0);
#else
StructuredBuffer<uint> gOccluded : register(t4);
RWStructuredBuffer<SoftwareGiProbe> gProbes : register(u0);
#endif

cbuffer SoftwareGiLight : register(b0)
{
    float3 gLightPosition;
    float gLightRadius;
    float3 gLightGain;
    uint gTraceVisibility;
    uint gRaysPerProbe;
    uint gRayCount;
#ifdef SOFTWARE_GI_PIXEL_RADIANCE
    uint gPixelCount;
    uint gAccumulateSamples;
    uint gPixelDenoiser;
    float3 gViewDepthDirection;
    float gViewDepthOffset;
#endif
}

void getHitSurface(SoftwareGiHit hit, out float3 position, out float3 normal)
{
    const uint i = 3 * hit.primitive_index;
    const float3 a = gVertices[i];
    const float3 ab = gVertices[i + 1] - a;
    const float3 ac = gVertices[i + 2] - a;
    position = a + hit.uv.x * ab + hit.uv.y * ac;
    normal = normalize(cross(ab, ac));
}

#ifdef SOFTWARE_GI_SHADOW_RAYS
[numthreads(64, 1, 1)]
void computeShader(uint3 id : SV_DispatchThreadID)
{
    const uint index = id.x;
    if (index >= gRayCount)
    {
        return;
    }
    const SoftwareGiHit hit = gHits[index];
    SoftwareGiRay shadow = { float3(0.0, 0.0, 0.0), 0.0, float3(0.0, 1.0, 0.0), 0.0 };
    if (gRays[index].max_t > 0.0 && hit.instance != kSoftwareGiMiss)
    {
        float3 position, normal;
        getHitSurface(hit, position, normal);
        if (dot(normal, gRays[index].direction) < 0.0)
        {
            shadow.origin = position + normal * kSoftwareGiRayBias;
            const float3 to_light = gLightPosition - shadow.origin;
            const float distance = length(to_light);
            if (distance > 2.0 * kSoftwareGiRayBias && distance < gLightRadius && dot(normal, to_light) > 0.0)
            {
                shadow.min_t = kSoftwareGiRayBias;
                shadow.direction = to_light / distance;
                shadow.max_t = distance - kSoftwareGiRayBias;
            }
        }
    }
    gShadowRays[index] = shadow;
}
#else

float3 evaluateHitLighting(SoftwareGiHit hit, float3 position, float3 normal)
{
    const float3 to_light = gLightPosition - position;
    const float distance_squared = dot(to_light, to_light);
    const float cosine = saturate(dot(to_light, normal) * rsqrt(max(distance_squared, 1e-6)));
    const float cutoff = saturate(1.0 - distance_squared / max(gLightRadius * gLightRadius, 1e-6));
    const float attenuation = cutoff * cutoff / max(distance_squared, 0.01);
    return gDiffuse[hit.primitive_index] * gLightGain * (cosine * attenuation / kPi);
}

#ifdef SOFTWARE_GI_PIXEL_RADIANCE
[numthreads(64, 1, 1)]
void computeShader(uint3 id : SV_DispatchThreadID)
{
    const uint pixel_index = id.x;
    if (pixel_index >= gPixelCount)
    {
        return;
    }
    const bool track_hit_distance = gPixelDenoiser != 0;
    const bool reblur = gPixelDenoiser == 1;
    const float view_z = abs(dot(gRays[pixel_index].origin, gViewDepthDirection) + gViewDepthOffset);
    // REBLUR's default diffuse hit-distance normalization. A miss has normalized distance 1.
    const float inverse_hit_distance_range = rcp(3.0 + 0.1 * view_z);
    float4 signal = 0.0;
    for (uint index = pixel_index; index < gRayCount; index += gPixelCount)
    {
        const SoftwareGiRay ray = gRays[index];
        const SoftwareGiHit hit = gHits[index];
        const bool lit = gTraceVisibility == 0 || gOccluded[index] == kSoftwareGiMiss;
        float hit_distance = reblur ? 1.0 : ray.max_t;
        if (ray.max_t > 0.0 && hit.instance != kSoftwareGiMiss && (lit || track_hit_distance))
        {
            float3 position, normal;
            getHitSurface(hit, position, normal);
            if (dot(normal, ray.direction) < 0.0)
            {
                if (lit)
                {
                    signal.rgb += evaluateHitLighting(hit, position, normal);
                }
                if (track_hit_distance)
                {
                    // Distance describes the bounce geometry even when that surface is in shadow.
                    const float distance = max(dot(position - ray.origin, ray.direction), 1e-4);
                    hit_distance = reblur ? saturate(distance * inverse_hit_distance_range) : distance;
                }
            }
        }
        signal.w += track_hit_distance ? hit_distance : 0.0;
    }
    if (gAccumulateSamples != 0)
    {
        signal += gRadiance[pixel_index];
    }
    gRadiance[pixel_index] = signal;
}
#else
[numthreads(32, 1, 1)]
void computeShader(uint3 id : SV_DispatchThreadID)
{
    const uint probe_count = kSoftwareGiGridSize * kSoftwareGiGridSize * kSoftwareGiGridSize;
    if (id.x >= probe_count)
    {
        return;
    }

    SoftwareGiProbe probe = (SoftwareGiProbe)0;
    float weights[6] = (float[6])0;
    uint front_hits = 0;
    uint back_hits = 0;
    for (uint sample_index = 0; sample_index < gRaysPerProbe; ++sample_index)
    {
        const uint index = id.x * gRaysPerProbe + sample_index;
        const SoftwareGiRay ray = gRays[index];
        const SoftwareGiHit hit = gHits[index];
        float distance = ray.max_t;
        float3 radiance = 0.0;
        if (hit.instance != kSoftwareGiMiss)
        {
            float3 position, normal;
            getHitSurface(hit, position, normal);
            distance = length(position - ray.origin);
            const bool front_face = dot(normal, ray.direction) < 0.0;
            front_hits += front_face ? 1 : 0;
            back_hits += front_face ? 0 : 1;
            if (front_face && (gTraceVisibility == 0 || gOccluded[index] == kSoftwareGiMiss))
            {
                radiance = evaluateHitLighting(hit, position, normal);
            }
        }
        const float3 weight = abs(ray.direction);
        const uint3 lobe = getSoftwareGiLobes(ray.direction);
        [unroll]
        for (uint axis = 0; axis < 3; ++axis)
        {
            probe.irradiance[lobe[axis]].rgb += radiance * weight[axis];
            probe.distance_moments[lobe[axis]] += float2(distance, distance * distance) * weight[axis];
            weights[lobe[axis]] += weight[axis];
        }
    }
    // A probe enclosed by a solid sees mostly back faces and must not contribute to nearby receivers.
    const float valid = back_hits <= max(front_hits, gRaysPerProbe / 4) ? 1.0 : 0.0;
    [unroll]
    for (uint lobe = 0; lobe < 6; ++lobe)
    {
        const float inverse_weight = rcp(max(weights[lobe], 1e-4));
        probe.irradiance[lobe] = float4(probe.irradiance[lobe].rgb * inverse_weight, valid);
        probe.distance_moments[lobe] *= inverse_weight;
    }
    gProbes[id.x] = probe;
}
#endif
#endif
