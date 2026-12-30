#ifndef BOREAL_RAY_TRAVERSAL_HLSLI
#define BOREAL_RAY_TRAVERSAL_HLSLI

#ifdef __cplusplus
#include "types.hlsli"

namespace render {
#else
#include "shared/types.hlsli"
#endif

static const ShaderUint kWideTraceGroupSize = 128;
static const ShaderUint kWideStackCapacity = 64;
static const ShaderUint kSharedWideLocalStackSize = 8;
// Bound concurrent spill storage. Each group can process multiple batches in the same dispatch.
static const ShaderUint kSharedWideStackSlots = 2048 * kWideTraceGroupSize;

// Indexed batches store the exact active count, Dispatch(X, Y, Z), then source indices.
static const ShaderUint kRayDispatchWord = 1;
static const ShaderUint kRayIndexHeaderWords = kRayDispatchWord + 3;

#ifdef __cplusplus
}  // namespace render
#endif

#endif // BOREAL_RAY_TRAVERSAL_HLSLI
