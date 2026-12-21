#ifndef BOREAL_RAYTRACING_HLSLI
#define BOREAL_RAYTRACING_HLSLI

// Shared structured-buffer ABI. Keep in sync with engine/render/interface/raytracing.h.
static const uint kRayTracingMiss = 0xffffffff;

struct RayTracingRay
{
    float3 origin;
    float min_t;
    float3 direction;
    float max_t;
};

struct RayTracingHit
{
    float2 uv;
    uint instance;
    uint primitive_index;
};

// Converts a backend-local hit to a primitive in the shared world-space surface buffers.
struct RayTracingInstanceHitRemap
{
    uint first_triangle;
    uint triangle_count;
    uint mirrored;
    uint uses_primitive_remap;
};

static const uint kRayHitStride = sizeof(RayTracingHit);
static const uint kRayAnyHitStride = sizeof(uint);
static const uint kRayInstanceOffset = sizeof(float2);

#endif
