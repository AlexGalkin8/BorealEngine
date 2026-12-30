#pragma once

#include <engine/render/interface/raytracing.h>
#include <engine/render/renderer.h>

#include <algorithm>
#include <cstdint>


namespace render {

class ICommandList;

// One full-resolution sample per batch. Extra samples reuse the same scratch buffers.
inline constexpr uint32_t kRayBatchSize = kSoftwareGiMaxTraceWidth * kSoftwareGiMaxTraceHeight;
// A sample plane is indivisible. Sky and GI must use identical boundaries for partial batches.
constexpr uint32_t raySamplesPerBatch(uint32_t pixels, uint32_t samples)
{
	return pixels ? std::min(samples, kRayBatchSize / pixels) : 0u;
}

inline constexpr uint32_t kRayStride = sizeof(RayTracingRay);
inline constexpr uint32_t kRayHitStride = sizeof(RayTracingHit);
inline constexpr uint32_t kRayAnyHitStride = sizeof(uint32_t);

// The native trace declares its ray, hit and acceleration structure bindings to the active graph.
bool traceRayBatch(IRayTracing& tracer, ICommandList& commands, IBuffer& geometry, IBuffer& rays, IBuffer& hits,
	uint32_t count, bool closest, ERayTraceStage stage, uint32_t second_count = 0,
	ERayTraceStage second_stage = ERayTraceStage::kSpecularPrimary, IBuffer* csm_results = nullptr);

}  // namespace render
