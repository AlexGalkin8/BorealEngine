#ifndef BOREAL_TYPES_HLSLI
#define BOREAL_TYPES_HLSLI

#ifdef __cplusplus
#include <engine/math/matrix.h>

#include <cstdint>

// Preserve CPU aggregate defaults without emitting member initializers in HLSL.
#define BOREAL_SHADER_DEFAULT(...) = __VA_ARGS__

namespace render {

using ShaderUint = uint32_t;
using ShaderUint2 = uint32_t[2];
using ShaderFloat3 = float[3];
using ShaderFloat4 = float[4];
using ShaderVector2 = math::Vector2;
using ShaderVector3 = math::Vector3;
using ShaderVector4 = math::Vector4;
using ShaderMatrix = math::Matrix4x4;

} // namespace render
#else
#define BOREAL_SHADER_DEFAULT(...)

typedef uint ShaderUint;
typedef uint2 ShaderUint2;
typedef float3 ShaderFloat3;
typedef float4 ShaderFloat4;
typedef float2 ShaderVector2;
typedef float3 ShaderVector3;
typedef float4 ShaderVector4;
typedef float4x4 ShaderMatrix;
#endif

#endif // BOREAL_TYPES_HLSLI
