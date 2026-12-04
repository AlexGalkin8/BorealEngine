#pragma once

#include <cstdint>
#include <string_view>


namespace core {

enum class EGpuApi
{
	kD3D12,
	kOther
};


struct GpuClockCalibration
{
	uint64_t capture_id = 0;
	uint64_t gpu_ticks = 0;
	uint64_t cpu_ticks = 0;
	// CPU timestamp in the profiler's clock, sampled immediately after clock calibration.
	int64_t observer_ticks = 0;
};


struct GpuQueueTiming
{
	uint64_t id = 0;
	EGpuApi api = EGpuApi::kOther;
	// Stable for the lifetime of the process.
	std::string_view name;
	uint64_t gpu_frequency = 0;
	uint64_t cpu_frequency = 0;
	GpuClockCalibration calibration;
};


inline constexpr uint32_t kNoGpuTimingParent = UINT32_MAX;


struct GpuTimingSample
{
	std::string_view name;
	uint64_t capture_id = 0;
	int64_t cpu_begin = 0;
	int64_t cpu_end = 0;
	uint32_t cpu_thread = 0;
	uint64_t gpu_begin = 0;
	uint64_t gpu_end = 0;
	uint32_t parent_index = kNoGpuTimingParent;
};

}  // namespace core
