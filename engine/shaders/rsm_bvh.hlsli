#ifndef BOREAL_RSM_BVH_HLSLI
#define BOREAL_RSM_BVH_HLSLI

#include "bvh.hlsli"

struct RsmBvhInstance
{
    float4x4 world_to_local;
    uint blas_root;
    uint active;
};

bool traceRsmBvhAny(StructuredBuffer<BvhNode> tlas_nodes, StructuredBuffer<BvhNode> blas_nodes,
    StructuredBuffer<BvhTriangle> blas_triangles, StructuredBuffer<RsmBvhInstance> instances, BvhRay ray, uint node_count)
{
    uint node_index = 0;
    [loop]
    while (node_index < node_count)
    {
        const BvhNode node = tlas_nodes[node_index];
        if (any(node.bounds_min > node.bounds_max) || !intersectsBvhBounds(ray, node))
        {
            node_index = node.escape_index;
            continue;
        }

        // Zero marks internal nodes. Each TLAS leaf points to one instance.
        if (node.triangle_info != 0)
        {
            const RsmBvhInstance instance = instances[node.triangle_info - 1];
            if (instance.active != 0)
            {
                const float3x3 inverse_basis = (float3x3)instance.world_to_local;
                const float3 local_origin = mul(instance.world_to_local, float4(ray.origin, 1.0)).xyz;
                const float3 local_direction = mul(inverse_basis, ray.direction);
                // Keep the ray parameter in world units so the endpoint biases survive scaling.
                const BvhRay local_ray = makeBvhRay(local_origin, local_direction, ray.min_distance, ray.max_distance, 0.0);
                // The scalar triple product in the triangle test scales with the determinant of the affine basis.
                const float min_determinant = kBvhMinTriangleDeterminant * abs(determinant(inverse_basis));
                const uint blas_end = blas_nodes[instance.blas_root].escape_index;
                if (traceBvhAny(blas_nodes, blas_triangles, local_ray, instance.blas_root, blas_end, min_determinant))
                {
                    return true;
                }
            }
        }
        ++node_index;
    }
    return false;
}

#endif
