#ifndef BOREAL_BVH_HLSLI
#define BOREAL_BVH_HLSLI

struct BvhNode
{
    float3 bounds_min;
    uint escape_index;
    float3 bounds_max;
    uint triangle_info;
};

struct BvhTriangle
{
    float3 p0;
    float3 edge1;
    float3 edge2;
};

struct BvhRay
{
    float3 origin;
    float3 direction;
    float3 inverse_direction;
    bool3 parallel;
    float min_distance;
    float max_distance;
};

static const float kBvhMinRayDirection = 1e-8;
static const float kBvhMinTriangleDeterminant = 1e-9;
static const float kBvhTriangleEdgeTolerance = 1e-6;
static const uint kBvhLeafCountShift = 28;
static const uint kBvhFirstTriangleMask = (1u << kBvhLeafCountShift) - 1u;

bool intersectsBvhBounds(BvhRay ray, BvhNode node)
{
    const float3 min_offset = node.bounds_min - ray.origin;
    const float3 max_offset = node.bounds_max - ray.origin;
    const bool3 outside_slab = select(min_offset > 0.0, true, max_offset < 0.0);
    if (any(select(ray.parallel, outside_slab, false)))
    {
        return false;
    }

    const float3 t0 = min_offset * ray.inverse_direction;
    const float3 t1 = max_offset * ray.inverse_direction;
    const float3 near_distance = select(ray.parallel, ray.min_distance, min(t0, t1));
    const float3 far_distance = select(ray.parallel, ray.max_distance, max(t0, t1));
    const float entry = max(ray.min_distance, max(near_distance.x, max(near_distance.y, near_distance.z)));
    const float exit = min(ray.max_distance, min(far_distance.x, min(far_distance.y, far_distance.z)));
    return entry <= exit;
}

bool intersectsBvhTriangle(BvhRay ray, BvhTriangle primitive, float min_determinant)
{
    const float3 p = cross(ray.direction, primitive.edge2);
    const float determinant = dot(primitive.edge1, p);
    if (abs(determinant) <= min_determinant)
    {
        return false;
    }

    const float inverse_determinant = rcp(determinant);
    const float3 offset = ray.origin - primitive.p0;
    const float u = dot(offset, p) * inverse_determinant;
    const float3 q = cross(offset, primitive.edge1);
    const float v = dot(ray.direction, q) * inverse_determinant;
    const float distance = dot(primitive.edge2, q) * inverse_determinant;
    return u >= -kBvhTriangleEdgeTolerance && v >= -kBvhTriangleEdgeTolerance && u + v <= 1.0 + kBvhTriangleEdgeTolerance &&
        distance > ray.min_distance && distance < ray.max_distance;
}

bool intersectsBvhTriangle(BvhRay ray, BvhTriangle primitive)
{
    return intersectsBvhTriangle(ray, primitive, kBvhMinTriangleDeterminant);
}

BvhRay makeBvhRay(float3 origin, float3 direction, float min_distance, float max_distance, float min_direction)
{
    BvhRay ray;
    ray.origin = origin;
    ray.direction = direction;
    ray.parallel = abs(direction) <= min_direction;
    ray.inverse_direction = rcp(select(ray.parallel, 1.0, direction));
    ray.min_distance = min_distance;
    ray.max_distance = max_distance;
    return ray;
}

BvhRay makeBvhRay(float3 origin, float3 direction, float min_distance, float max_distance)
{
    return makeBvhRay(origin, direction, min_distance, max_distance, kBvhMinRayDirection);
}

bool traceBvhAny(StructuredBuffer<BvhNode> nodes, StructuredBuffer<BvhTriangle> triangles,
    BvhRay ray, uint node_start, uint node_end, float min_determinant)
{
    // Nodes are stored in depth-first order. A miss jumps over the entire subtree.
    uint node_index = node_start;
    [loop]
    while (node_index < node_end)
    {
        const BvhNode node = nodes[node_index];
        if (!intersectsBvhBounds(ray, node))
        {
            node_index = node.escape_index;
            continue;
        }

        const uint first_triangle = node.triangle_info & kBvhFirstTriangleMask;
        const uint triangle_count = node.triangle_info >> kBvhLeafCountShift;
        [loop]
        for (uint index = 0; index < triangle_count; ++index)
        {
            if (intersectsBvhTriangle(ray, triangles[first_triangle + index], min_determinant))
            {
                return true;
            }
        }
        ++node_index;
    }
    return false;
}

bool traceBvhAny(StructuredBuffer<BvhNode> nodes, StructuredBuffer<BvhTriangle> triangles, BvhRay ray, uint node_count)
{
    return traceBvhAny(nodes, triangles, ray, 0, node_count, kBvhMinTriangleDeterminant);
}

#endif
