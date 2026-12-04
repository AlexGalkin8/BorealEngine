#pragma once

#ifdef BOREAL_PROFILING

#include "gputiming.h"

#include <cstdint>
#include <initializer_list>
#include <source_location>
#include <span>
#include <string_view>


namespace core {

class IProfiler
{
public:
	struct CpuZone
	{
		uint64_t capture_id = 0;
		uint32_t id = 0;
		bool active = false;
	};

	struct Trigger
	{
		uint32_t id;
		const char* name;
	};

	using TriggerCallback = void (*)(uint32_t id);

	static IProfiler* get();

	// Zero indicates that the profiler is inactive.
	virtual uint64_t getCaptureId() const = 0;
	virtual CpuZone beginCpuZone(std::string_view name, const std::source_location& location) = 0;
	virtual void endCpuZone(CpuZone zone) = 0;

	// GPU recording can run on multiple threads. These stamps use the profiler's CPU clock and thread IDs.
	virtual int64_t getCpuTimestamp() const = 0;
	virtual uint32_t getCpuThread() const = 0;
	// Each queue publishes one completed command list at a time. Samples are borrowed and ordered by zone entry.
	virtual void recordGpuTimings(const GpuQueueTiming& queue, std::span<const GpuTimingSample> samples) = 0;
	virtual void releaseGpuQueue(uint64_t queue_id) = 0;

	virtual void markFrame() = 0;
	virtual void recordPlot(const char* name, int64_t value) = 0;
	virtual void recordMessage(std::string_view message) = 0;
	// Consume the tightly packed, top-down RGBA8 pixels before returning.
	virtual void recordFrameImage(uint64_t capture_id, const void* pixels, uint16_t width, uint16_t height, uint8_t offset) = 0;
	// Register once, with static names and a callback safe to invoke from a profiler thread.
	virtual void registerTriggers(std::initializer_list<Trigger> triggers, TriggerCallback callback) = 0;

	virtual ~IProfiler() = default;
};

}  // namespace core

#endif
