#pragma once

#include <engine/render/interface/gpuresourcemanager.h>
#include <engine/render/interface/raytracing.h>
#include <engine/render/renderer.h>

#include <cstdint>
#include <memory>
#include <vector>


namespace render {

class ICommandList;
class IRenderDevice;

// One full-resolution sample per batch. Extra samples reuse the same scratch buffers.
inline constexpr uint32_t kRayBatchSize = kSoftwareGiMaxTraceWidth * kSoftwareGiMaxTraceHeight;
inline constexpr uint32_t kRayStride = sizeof(RayTracingRay);
inline constexpr uint32_t kRayHitStride = sizeof(RayTracingHit);
inline constexpr uint32_t kRayAnyHitStride = sizeof(uint32_t);

class RayBufferStorage final
{
public:
	explicit RayBufferStorage(GpuResourceManager& resources) : resources_(resources) {}
	RayBufferStorage(const RayBufferStorage&) = delete;
	RayBufferStorage& operator=(const RayBufferStorage&) = delete;

	IBuffer* allocate(uint32_t count, uint32_t stride, const char* name);

private:
	GpuResourceManager& resources_;
	std::vector<UniqueBuffer> buffers_;
};

struct RayBatchBuffers
{
	explicit RayBatchBuffers(GpuResourceManager& resources) : storage(resources) {}

	static bool prepare(std::unique_ptr<RayBatchBuffers>& batch, IRenderDevice& device, uint64_t last_use,
		uint32_t count, bool closest_hit, const char* ray_name, const char* hit_name);

	static void recordSubmission(std::unique_ptr<RayBatchBuffers>& batch, IRenderDevice& device, FenceValue fence);

	RayBufferStorage storage;
	IBuffer* rays = nullptr;
	IBuffer* hits = nullptr;
	uint32_t capacity = 0;
	uint32_t hit_stride = 0;

private:
	static constexpr uint32_t kRetentionFrames = 30;
	FenceValue last_use_ = 0;
	uint32_t requested_ = 0;
	uint32_t idle_frames_ = 0;
	uint32_t oversized_frames_ = 0;
};

// Standalone dispatches start and finish in Common. Sky keeps UAVs live across multiple dispatches.
bool traceRayBatch(IRayTracing& tracer, ICommandList& commands, IBuffer& geometry, IBuffer& rays, IBuffer& hits,
	uint32_t count, bool closest, ERayTraceStage stage, uint32_t second_count = 0,
	ERayTraceStage second_stage = ERayTraceStage::kSpecularPrimary, IBuffer* csm_results = nullptr);

}  // namespace render
