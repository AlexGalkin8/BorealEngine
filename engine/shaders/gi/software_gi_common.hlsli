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
