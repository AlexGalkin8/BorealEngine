#include "gi/software_gi_common.hlsli"
#include "shader_constants.hlsli"

StructuredBuffer<SoftwareGiRay> gRays : register(t0);
StructuredBuffer<SoftwareGiHit> gHits : register(t1);
StructuredBuffer<float3> gVertices : register(t2);

#if defined(SOFTWARE_GI_BOUNCE_RADIANCE) || defined(SOFTWARE_GI_ACCUMULATED_BOUNCES)
struct SoftwareGiBouncePath
{
    float3 throughput;
    float3 radiance;
};
#endif

#if defined(SOFTWARE_GI_BOUNCE_RAYS)
#include "hemisphere_sampling.hlsli"
RWStructuredBuffer<SoftwareGiRay> gBounceRays : register(u0);
#elif defined(SOFTWARE_GI_SHADOW_RAYS)
RWStructuredBuffer<SoftwareGiRay> gShadowRays : register(u0);
#else
#define BOREAL_MESH_MATERIAL_NO_BINDINGS
#include "mesh_material.hlsli"

struct SurfaceTriangle
{
    uint3 vertices;
    uint material;
};

struct SurfaceMaterial
{
    float3 base_color_factor;
    float metallic_factor;
    uint base_color_texture;
    uint metallic_texture;
    uint flags;
};

struct SurfaceVertex
{
    float2 base_uv;
    float2 metallic_uv;
    float3 color;
};

StructuredBuffer<SurfaceTriangle> gTriangles : register(t3);
StructuredBuffer<uint> gPointOccluded : register(t4);
StructuredBuffer<uint> gSunOccluded : register(t5);
StructuredBuffer<SurfaceMaterial> gMaterials : register(t6);
StructuredBuffer<SurfaceVertex> gSurfaceVertices : register(t7);
Texture2D<float4> gMaterialTextures[] : register(t8);

#ifdef SOFTWARE_GI_ACCUMULATED_BOUNCES
StructuredBuffer<SoftwareGiBouncePath> gBouncePaths : register(t0, space1);
#endif

#if defined(SOFTWARE_GI_PIXEL_RADIANCE) || defined(SOFTWARE_GI_BOUNCE_RADIANCE)
StructuredBuffer<float4> gSkyIrradiance : register(t0, space2);
#endif

#ifdef SOFTWARE_GI_PIXEL_RADIANCE
#ifdef SOFTWARE_GI_SPECULAR
#include "environment_sampling.hlsli"
Texture2D<float4> gSpecularEnvironment : register(t1, space2);
StructuredBuffer<float4> gSpecularWeights : register(t2, space2);
#endif
RWStructuredBuffer<float4> gRadiance : register(u0);
#elif defined(SOFTWARE_GI_BOUNCE_RADIANCE)
RWStructuredBuffer<SoftwareGiBouncePath> gBouncePaths : register(u0);
#else
RWStructuredBuffer<SoftwareGiProbe> gProbes : register(u0);
#endif
#endif

#ifdef SOFTWARE_GI_BOUNCE_RAYS
cbuffer SoftwareGiBounce : register(b0)
{
    uint gPixelCount;
    uint gRayCount;
    uint gSampleOffset;
    uint gBounceIndex;
}
#else
cbuffer SoftwareGiLight : register(b0)
{
    float3 gPointPosition;
    float gPointRadius;
    float3 gPointGain;
    uint gPointShadows;
    float3 gSunDirection;
    uint gSunShadows;
    float3 gSunGain;
    float gSunTraceDistance;
    uint gRaysPerProbe;
    uint gRayCount;
    uint gTraceSun;
    uint gBounceIndex;
#ifdef SOFTWARE_GI_PIXEL_RADIANCE
    uint gPixelCount;
    uint gAccumulateSamples;
    uint gPixelDenoiser;
    float gViewDepthOffset;
    float3 gViewDepthDirection;
    float gSkyIntensity;
#elif defined(SOFTWARE_GI_BOUNCE_RADIANCE)
    float gSkyIntensity;
#endif
}
#endif

#if defined(SOFTWARE_GI_BOUNCE_RAYS)
[numthreads(64, 1, 1)]
void computeShader(uint3 id : SV_DispatchThreadID)
{
    const uint index = id.x;
    if (index >= gRayCount)
    {
        return;
    }
    const SoftwareGiRay incoming = gRays[index];
    const SoftwareGiHit hit = gHits[index];
    SoftwareGiRay ray = { float3(0.0, 0.0, 0.0), 0.0, float3(0.0, 1.0, 0.0), 0.0 };
    if (incoming.max_t > 0.0 && hit.instance != kSoftwareGiMiss)
    {
        float3 position, normal;
        getSoftwareGiHitSurface(gVertices, hit, position, normal);
        if (dot(normal, incoming.direction) < 0.0)
        {
            // Use a separate sequence at each depth, indexed by the absolute sample number.
            const uint pixel_index = index % gPixelCount;
            const uint sample_index = gSampleOffset + index / gPixelCount;
            uint hash = (pixel_index * 747796405u) ^ (sample_index * 2891336453u + gBounceIndex * 277803737u);
            hash = (hash ^ (hash >> 16)) * 2246822519u;
            hash ^= hash >> 13;
            const float2 xi = (float2(hash & 65535u, hash >> 16) + 0.5) / 65536.0;
            float3 tangent, bitangent;
            buildOrthonormalBasis(normal, tangent, bitangent);
            float sine, cosine;
            sincos(2.0 * kPi * xi.y, sine, cosine);
            ray.origin = position + normal * kSoftwareGiRayBias;
            ray.min_t = kSoftwareGiRayBias;
            ray.direction = normal * sqrt(1.0 - xi.x) + sqrt(xi.x) * (tangent * cosine + bitangent * sine);
            ray.max_t = incoming.max_t;
        }
    }
    gBounceRays[index] = ray;
}
#elif defined(SOFTWARE_GI_SHADOW_RAYS)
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
        getSoftwareGiHitSurface(gVertices, hit, position, normal);
        if (dot(normal, gRays[index].direction) < 0.0)
        {
            shadow.origin = position + normal * kSoftwareGiRayBias;
            if (gTraceSun != 0)
            {
                if (dot(normal, gSunDirection) > 0.0)
                {
                    // The BVH bounds diagonal covers all possible blockers from a hit inside the scene.
                    shadow.min_t = kSoftwareGiRayBias;
                    shadow.direction = gSunDirection;
                    shadow.max_t = gSunTraceDistance;
                }
            }
            else
            {
                const float3 to_light = gPointPosition - shadow.origin;
                const float distance = length(to_light);
                if (distance > 2.0 * kSoftwareGiRayBias && distance < gPointRadius && dot(normal, to_light) > 0.0)
                {
                    shadow.min_t = kSoftwareGiRayBias;
                    shadow.direction = to_light / distance;
                    shadow.max_t = distance - kSoftwareGiRayBias;
                }
            }
        }
    }
    gShadowRays[index] = shadow;
}
#else

float3 getHitDiffuseReflectance(SoftwareGiHit hit)
{
    const SurfaceTriangle hit_triangle = gTriangles[hit.primitive_index];
    const SurfaceMaterial material = gMaterials[hit_triangle.material];
    const SurfaceVertex a = gSurfaceVertices[hit_triangle.vertices.x];
    const SurfaceVertex b = gSurfaceVertices[hit_triangle.vertices.y];
    const SurfaceVertex c = gSurfaceVertices[hit_triangle.vertices.z];
    const float3 weights = float3(1.0 - hit.uv.x - hit.uv.y, hit.uv);

    float3 base_color = material.base_color_factor * (a.color * weights.x + b.color * weights.y + c.color * weights.z);
    if (material.base_color_texture != 0)
    {
        const float2 uv = a.base_uv * weights.x + b.base_uv * weights.y + c.base_uv * weights.z;
        const Texture2D<float4> texture_source = gMaterialTextures[NonUniformResourceIndex(material.base_color_texture)];
        // Secondary rays have no screen-space derivatives. Sample an explicit mip from the same sRGB view as the G-buffer.
        if ((material.flags & kMaterialFlagClampBaseColorU) != 0)
        {
            base_color *= texture_source.SampleLevel(gLinearClampUSampler, uv, 0.0).rgb;
        }
        else
        {
            base_color *= texture_source.SampleLevel(gLinearWrapSampler, uv, 0.0).rgb;
        }
    }

    float metallic = material.metallic_factor;
    if (material.metallic_texture != 0)
    {
        const float2 uv = a.metallic_uv * weights.x + b.metallic_uv * weights.y + c.metallic_uv * weights.z;
        const Texture2D<float4> texture_source = gMaterialTextures[NonUniformResourceIndex(material.metallic_texture)];
        metallic *= texture_source.SampleLevel(gLinearWrapSampler, uv, 0.0).b;
    }
    return base_color * ((1.0 - saturate(metallic)) * 0.96);
}

float3 evaluateHitIrradiance(uint index, float3 position, float3 normal)
{
    float3 irradiance = 0.0;
    if (gPointRadius > 0.0 && (gPointShadows == 0 || gPointOccluded[index] == kSoftwareGiMiss))
    {
        const float3 to_light = gPointPosition - position;
        const float distance_squared = dot(to_light, to_light);
        const float cosine = saturate(dot(to_light, normal) * rsqrt(max(distance_squared, 1e-6)));
        const float cutoff = saturate(1.0 - distance_squared / max(gPointRadius * gPointRadius, 1e-6));
        const float attenuation = cutoff * cutoff / max(distance_squared, 0.01);
        irradiance += gPointGain * (cosine * attenuation);
    }
    if (gSunShadows == 0 || gSunOccluded[index] == kSoftwareGiMiss)
    {
        irradiance += gSunGain * saturate(dot(normal, gSunDirection));
    }
    return irradiance;
}

#if defined(SOFTWARE_GI_BOUNCE_RADIANCE)
[numthreads(64, 1, 1)]
void computeShader(uint3 id : SV_DispatchThreadID)
{
    const uint index = id.x;
    if (index >= gRayCount)
    {
        return;
    }
    SoftwareGiBouncePath path = { float3(1.0, 1.0, 1.0), float3(0.0, 0.0, 0.0) };
    if (gBounceIndex > 1)
    {
        path = gBouncePaths[index];
    }
    const SoftwareGiRay ray = gRays[index];
    const SoftwareGiHit hit = gHits[index];
    if (ray.max_t > 0.0 && hit.instance != kSoftwareGiMiss)
    {
        float3 position, normal;
        getSoftwareGiHitSurface(gVertices, hit, position, normal);
        if (dot(normal, ray.direction) < 0.0)
        {
            // Cosine-weighted sampling cancels the Lambert cosine and 1/pi in the sampling weight.
            path.throughput *= getHitDiffuseReflectance(hit);
            float3 incoming = 0.0;
            if (gSunShadows == 0 || gSunOccluded[index] == kSoftwareGiMiss)
            {
                const float cosine = saturate(dot(normal, gSunDirection));
                incoming = gSunGain * (cosine / kPi);
            }
            if (gSkyIntensity > 0.0)
            {
                // Sky rays already integrate irradiance divided by pi at this hit.
                incoming += gSkyIntensity * gSkyIrradiance[index].rgb;
            }
            path.radiance += path.throughput * incoming;
        }
    }
    gBouncePaths[index] = path;
}
#elif defined(SOFTWARE_GI_PIXEL_RADIANCE)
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
    // Diffuse REBLUR packs hit distance here. Specular REBLUR needs the receiver roughness, so it packs distance at its input.
    const float inverse_hit_distance_range = rcp(3.0 + 0.1 * view_z);
    float4 signal = 0.0;
    for (uint index = pixel_index; index < gRayCount; index += gPixelCount)
    {
        const SoftwareGiRay ray = gRays[index];
        const SoftwareGiHit hit = gHits[index];
#ifdef SOFTWARE_GI_SPECULAR
        // A rejected GGX direction has no sample, while an environment hit is effectively at infinity.
        float hit_distance = ray.max_t > 0.0 ? 65504.0 : 0.0;
#else
        float hit_distance = reblur ? 1.0 : ray.max_t;
#endif
        if (ray.max_t > 0.0 && hit.instance != kSoftwareGiMiss)
        {
            float3 position, normal;
            getSoftwareGiHitSurface(gVertices, hit, position, normal);
#ifdef SOFTWARE_GI_SPECULAR
            hit_distance = max(dot(position - ray.origin, ray.direction), 1e-4);
#endif
            if (dot(normal, ray.direction) < 0.0)
            {
                float3 incoming = evaluateHitIrradiance(index, position, normal) / kPi;
#ifdef SOFTWARE_GI_ACCUMULATED_BOUNCES
                incoming += gBouncePaths[index].radiance;
#endif
                if (gSkyIntensity > 0.0)
                {
                    incoming += gSkyIntensity * gSkyIrradiance[index].rgb;
                }
                if (any(incoming > 0.0))
                {
                    const float3 reflected = getHitDiffuseReflectance(hit) * incoming;
#ifdef SOFTWARE_GI_SPECULAR
                    signal.rgb += gSpecularWeights[index].rgb * reflected;
#else
                    signal.rgb += reflected;
#endif
                }
#ifndef SOFTWARE_GI_SPECULAR
                if (track_hit_distance)
                {
                    // Distance describes the bounce geometry even when that surface is in shadow.
                    const float distance = max(dot(position - ray.origin, ray.direction), 1e-4);
                    hit_distance = reblur ? saturate(distance * inverse_hit_distance_range) : distance;
                }
#endif
            }
        }
#ifdef SOFTWARE_GI_SPECULAR
        else if (ray.max_t > 0.0)
        {
            signal.rgb += gSpecularWeights[index].rgb * max(sampleEquirectangular(gSpecularEnvironment, ray.direction), 0.0);
        }
#endif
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
            getSoftwareGiHitSurface(gVertices, hit, position, normal);
            distance = length(position - ray.origin);
            const bool front_face = dot(normal, ray.direction) < 0.0;
            front_hits += front_face ? 1 : 0;
            back_hits += front_face ? 0 : 1;
            if (front_face)
            {
                const float3 irradiance = evaluateHitIrradiance(index, position, normal);
                radiance = any(irradiance > 0.0) ? getHitDiffuseReflectance(hit) * (irradiance / kPi) : 0.0;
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
