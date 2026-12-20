#pragma once

#include <engine/render/raytracestats.h>
#include <engine/render/renderer.h>

#include <cstdint>
#include <memory>
#include <vector>


namespace render {

class D3D12RadeonRays;
class GpuResourceManager;
class IBuffer;
class ICommandList;
class IRenderDevice;

// One full-resolution sample per batch. Extra samples reuse the same scratch buffers.
inline constexpr uint32_t kSoftwareRayBatchSize = kSoftwareGiMaxTraceWidth * kSoftwareGiMaxTraceHeight;
inline constexpr uint32_t kSoftwareRayStride = 32;
inline constexpr uint32_t kSoftwareHitStride = 16;
inline constexpr uint32_t kSoftwareAnyHitStride = sizeof(uint32_t);

class SoftwareRayBuffers final
{
public:
	explicit SoftwareRayBuffers(GpuResourceManager& resources) : resources_(resources) {}
	SoftwareRayBuffers(const SoftwareRayBuffers&) = delete;
	SoftwareRayBuffers& operator=(const SoftwareRayBuffers&) = delete;
	~SoftwareRayBuffers();

	IBuffer* allocate(uint32_t count, uint32_t stride, const char* name);

private:
	GpuResourceManager& resources_;
	std::vector<IBuffer*> buffers_;
};

struct SoftwareRayBatch
{
	explicit SoftwareRayBatch(GpuResourceManager& resources) : storage(resources) {}

	static bool prepare(std::unique_ptr<SoftwareRayBatch>& batch, IRenderDevice& device, uint64_t last_use,
		uint32_t count, bool closest_hit, const char* ray_name, const char* hit_name);

	SoftwareRayBuffers storage;
	IBuffer* rays = nullptr;
	IBuffer* hits = nullptr;
	uint32_t capacity = 0;
	uint32_t hit_stride = 0;
};

// Standalone dispatches start and finish in Common. Sky keeps UAVs live across multiple dispatches.
bool traceSoftwareRays(D3D12RadeonRays& tracer, ICommandList& commands, IBuffer& geometry, IBuffer& rays, IBuffer& hits,
	uint32_t count, bool closest, ERayTraceStage stage, uint32_t second_count = 0,
	ERayTraceStage second_stage = ERayTraceStage::kSpecularPrimary, IBuffer* csm_results = nullptr);

}  // namespace render
