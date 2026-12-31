#ifndef BOREAL_MESH_DECALS_HLSLI
#define BOREAL_MESH_DECALS_HLSLI

#ifdef __cplusplus
#include "types.hlsli"

namespace render {
#else
#include "shared/types.hlsli"
#endif

static const float kDecalCellsPerMeter = 4.0f;
static const float kDecalFrontTolerance = 0.0005f;
static const float kDecalBarycentricTolerance = 1e-5f;
static const float kDecalDepth = 0.05f;
static const float kDecalFacing = 0.70f;
static const ShaderUint kDecalSubdivisions = 4u;
static const ShaderUint kDecalSubgrid = 0xffffffffu;

// Store signed grid coordinates as their unsigned bit patterns. Count zero is an empty hash slot.
// For count == kDecalSubgrid, first addresses a table of absolute offsets into the reference buffer.
// Consecutive offsets delimit one ordered triangle list per subcell (X varies fastest).
struct MeshDecalCell
{
    ShaderUint x;
    ShaderUint y;
    ShaderUint z;
    ShaderUint first;
    ShaderUint count;
};

struct MeshDecalTriangle
{
    ShaderVector3 origin;
    ShaderUint layer;
    ShaderVector3 normal;
    ShaderUint texture_index;
    ShaderVector3 gradient_b;
    ShaderUint flags;
    ShaderVector3 gradient_c;
    ShaderVector2 uv;
    ShaderVector2 uv_b;
    ShaderVector2 uv_c;
    ShaderVector4 color_a;
    ShaderVector4 color_b;
    ShaderVector4 color_c;
};

struct MeshDecalConstants
{
    ShaderMatrix inverse_view_projection;
    ShaderVector3 eye;
};

struct MeshDecalGridConstants
{
    ShaderUint cell_mask;
    ShaderUint large_count;
};

#ifdef __cplusplus
inline
#endif
ShaderUint meshDecalHash(ShaderUint x, ShaderUint y, ShaderUint z)
{
    return (x * 73856093u) ^ (y * 19349663u) ^ (z * 83492791u);
}

#ifdef __cplusplus
}  // namespace render
#endif
#endif // BOREAL_MESH_DECALS_HLSLI
