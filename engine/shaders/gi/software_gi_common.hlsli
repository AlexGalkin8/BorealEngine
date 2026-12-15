static const uint kSoftwareGiGridSize = 6;
static const float kSoftwareGiRayBias = 0.006;
static const uint kSoftwareGiMiss = 0xffffffff;

struct SoftwareGiRay
{
    float3 origin;
    float min_t;
    float3 direction;
    float max_t;
};

struct SoftwareGiHit
{
    float2 uv;
    uint instance;
    uint primitive_index;
};

void getSoftwareGiHitSurface(StructuredBuffer<float3> vertices, SoftwareGiHit hit, out float3 position, out float3 normal)
{
    const uint i = 3 * hit.primitive_index;
    const float3 a = vertices[i];
    const float3 ab = vertices[i + 1] - a;
    const float3 ac = vertices[i + 2] - a;
    position = a + hit.uv.x * ab + hit.uv.y * ac;
    normal = normalize(cross(ab, ac));
}

float softwareGiHitDistance(StructuredBuffer<float3> vertices, SoftwareGiRay ray, SoftwareGiHit hit)
{
    float3 position, normal;
    getSoftwareGiHitSurface(vertices, hit, position, normal);
    return dot(position - ray.origin, ray.direction);
}

struct SoftwareGiProbe
{
    float4 irradiance[6];
    float2 distance_moments[6];
};

uint getSoftwareGiProbeIndex(uint3 cell)
{
    return cell.x + kSoftwareGiGridSize * (cell.y + kSoftwareGiGridSize * cell.z);
}

uint3 getSoftwareGiProbeCell(uint index)
{
    return uint3(index % kSoftwareGiGridSize, index / kSoftwareGiGridSize % kSoftwareGiGridSize,
        index / (kSoftwareGiGridSize * kSoftwareGiGridSize));
}

float3 softwareGiDominantDirectionWeights(float3 direction)
{
    return direction * direction;
}

uint3 getSoftwareGiLobes(float3 direction)
{
    return uint3(direction.x < 0.0 ? 1 : 0, direction.y < 0.0 ? 3 : 2, direction.z < 0.0 ? 5 : 4);
}
