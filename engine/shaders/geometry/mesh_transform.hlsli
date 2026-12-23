#ifndef BOREAL_MESH_TRANSFORM_HLSLI
#define BOREAL_MESH_TRANSFORM_HLSLI

#include "shared/geometry.hlsli"
#ifdef BOREAL_TERRAIN_GBUFFER
static const float4x4 gWorld = float4x4(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1);
#endif

#ifdef BOREAL_GPU_MESH_INSTANCES
ConstantBuffer<MeshDrawConstants> gMeshDraw : register(b0);
static const float4x4 gViewProjection = gMeshDraw.view_projection;
#elif defined(BOREAL_TERRAIN_GBUFFER) || defined(BOREAL_GPU_TRANSLUCENCY) || defined(BOREAL_BATCHED_SHADOWS)
cbuffer CameraCB : register(b0)
{
    float4x4 gViewProjection;
#ifdef BOREAL_GPU_TRANSLUCENCY
    uint gTranslucentInstanceBegin;
#elif defined(BOREAL_BATCHED_SHADOWS)
    uint gShadowDrawIndex;
#endif
}
#else
ConstantBuffer<CameraObjectConstants> gObject : register(b0);
static const float4x4 gWorld = gObject.world;
static const float4x4 gViewProjection = gObject.view_projection;
#endif

float4 projectMeshWorldPosition(float4 world_position)
{
    precise float4 clip_position = mul(gViewProjection, world_position);
    return clip_position;
}

#if defined(BOREAL_GPU_MESH_INSTANCES) || defined(BOREAL_GPU_TRANSLUCENCY)
#include "shared/culling.hlsli"

StructuredBuffer<MeshInstance> gMeshInstances : register(t5);

#ifdef BOREAL_GPU_MESH_INSTANCES
StructuredBuffer<uint> gVisibleMeshInstances : register(t6);

MeshInstance getMeshInstance(uint instance_id)
{
#ifdef BOREAL_GPU_GBUFFER
    const uint first_visible_instance = gGBufferDraws[gMeshDraw.first_instance].first_visible_instance;
#else
    const uint first_visible_instance = gMeshDraw.first_instance;
#endif
    return gMeshInstances[gVisibleMeshInstances[first_visible_instance + instance_id]];
}
#else
cbuffer ForwardDrawIndex : register(b3)
{
    uint gForwardDrawIndex;
}

float4x4 getTranslucentWorldMatrix()
{
    return gMeshInstances[gTranslucentInstanceBegin + gForwardDrawIndex].world;
}
#endif
#elif !defined(BOREAL_BATCHED_SHADOWS)
float4 transformMeshPositionToClipSpace(float3 position)
{
    return projectMeshWorldPosition(mul(gWorld, float4(position, 1.0)));
}
#endif

#ifdef BOREAL_FOLIAGE
#include "foliage/foliage_transform.hlsli"
#endif

#ifdef BOREAL_GPU_MESH_INSTANCES
typedef MeshInstance MeshVertexTransform;
#else
struct MeshVertexTransform
{
    float4x4 world;
#ifdef BOREAL_FOLIAGE
    FoliageInstanceData foliage;
#endif
};
#endif

MeshVertexTransform loadMeshVertexTransform(uint instance_id)
{
#ifdef BOREAL_GPU_MESH_INSTANCES
    return getMeshInstance(instance_id);
#else
    MeshVertexTransform transform;
#ifdef BOREAL_GPU_TRANSLUCENCY
    transform.world = getTranslucentWorldMatrix();
#elif defined(BOREAL_BATCHED_SHADOWS)
    transform.world = gShadowDraws[gShadowDrawIndex].world;
#else
    transform.world = gWorld;
#endif
#ifdef BOREAL_FOLIAGE
    transform.foliage = gFoliageInstances[instance_id];
#endif
    return transform;
#endif
}

float4 transformMeshPositionToWorldSpace(float3 position, MeshVertexTransform transform)
{
#ifdef BOREAL_FOLIAGE
    return transformFoliagePositionToWorldSpace(position, transform.foliage);
#else
    return mul(transform.world, float4(position, 1.0));
#endif
}

float3 transformMeshNormalToWorldSpace(float3 normal, float3x3 world, out float world_sign)
{
    const float3 axis_x = mul(world, float3(1.0, 0.0, 0.0));
    const float3 axis_y = mul(world, float3(0.0, 1.0, 0.0));
    const float3 axis_z = mul(world, float3(0.0, 0.0, 1.0));
    const float3 cofactor_x = cross(axis_y, axis_z);
    world_sign = sign(dot(axis_x, cofactor_x));

    // Signed cofactors preserve the inverse-transpose direction under nonuniform and mirrored scale.
    return world_sign * (normal.x * cofactor_x + normal.y * cross(axis_z, axis_x) + normal.z * cross(axis_x, axis_y));
}

#endif // BOREAL_MESH_TRANSFORM_HLSLI
