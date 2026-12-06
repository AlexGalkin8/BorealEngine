#pragma once

#ifdef BOREAL_PROFILING

#include "gputiming.h"

#include <cstdint>
#include <initializer_list>
#include <memory>
#include <source_location>
#include <span>
#include <string_view>


namespace core {

enum class EProfilePlotFormat
{
	kNumber,
	kMemory,
	kPercentage,
};

enum class EProfileParameterType
{
	kTrigger,
	kBool,
	kInt,
};


class IProfiler
{
public:
	class MutexProfile
	{
	public:
		virtual void recordWait() = 0;
		virtual void recordAcquisition() = 0;
		virtual void recordRelease() = 0;
		virtual ~MutexProfile() = default;
	};

	struct CpuZone
	{
		uint64_t capture_id = 0;
		uint32_t id = 0;
		bool active = false;
	};

	struct Section
	{
		uint64_t capture_id = 0;
		uint32_t id = 0;
	};

	struct Parameter
	{
		uint32_t id;
		const char* name;
		EProfileParameterType type = EProfileParameterType::kTrigger;
		int32_t value = 0;
		int32_t min_value = INT32_MIN;
		int32_t max_value = INT32_MAX;
	};

	using ParameterCallback = void (*)(uint32_t id, int32_t value);

	static IProfiler* get();

	// Zero indicates that the profiler is inactive.
	virtual uint64_t getCaptureId() const = 0;
	virtual CpuZone beginCpuZone(std::string_view name, const std::source_location& location, uint32_t callstack_depth = 0) = 0;
	// Annotate the innermost active CPU zone on its recording thread.
	virtual void setCpuZoneText(CpuZone zone, std::string_view text) = 0;
	virtual void setCpuZoneValue(CpuZone zone, uint64_t value) = 0;
	virtual void setCpuZoneColor(CpuZone zone, uint32_t rgb) = 0;
	virtual void endCpuZone(CpuZone zone) = 0;

	// Category zero is the default. Register a named category before using it.
	virtual void registerSectionCategory(uint16_t category, std::string_view name) = 0;
	// Sections can overlap and end on another thread. End each returned section once.
	virtual Section beginSection(std::string_view name, uint16_t category = 0) = 0;
	virtual void endSection(Section& section) = 0;

	// The name has static storage. The profile lives as long as its mutex.
	virtual std::unique_ptr<MutexProfile> createMutexProfile(const char* name, const std::source_location& location) = 0;

	// GPU recording can run on multiple threads. These stamps use the profiler's CPU clock and thread IDs.
	virtual int64_t getCpuTimestamp() const = 0;
	virtual uint32_t getCpuThread() const = 0;
	// Each queue publishes one completed command list at a time. Samples are borrowed and ordered by zone entry.
	virtual void recordGpuTimings(const GpuQueueTiming& queue, std::span<const GpuTimingSample> samples) = 0;
	virtual void releaseGpuQueue(uint64_t queue_id) = 0;

	// Reuse one static C string per pool. Each live allocation has a unique, non-null ID.
	virtual void recordMemoryAllocation(const char* pool, const void* allocation, uint64_t size, uint32_t callstack_depth = 0) = 0;
	virtual void recordMemoryFree(const void* allocation) = 0;

	virtual void markFrame() = 0;
	// Reuse one static name per plot. Configure its format before publishing samples.
	virtual void configurePlot(const char* name, EProfilePlotFormat format) = 0;
	virtual void recordPlot(const char* name, int64_t value) = 0;
	virtual void recordMessage(std::string_view message) = 0;
	// Publish process-wide metadata once. It is shared by subsequent captures.
	virtual void recordApplicationInfo(std::string_view info) = 0;
	// Consume the tightly packed, top-down RGBA8 pixels before returning.
	virtual void recordFrameImage(uint64_t capture_id, const void* pixels, uint16_t width, uint16_t height, uint8_t offset) = 0;
	// Register once, with unique IDs, static names, valid ranges and a profiler-thread-safe callback.
	virtual void registerParameters(std::initializer_list<Parameter> parameters, ParameterCallback callback) = 0;

	virtual ~IProfiler() = default;
};

}  // namespace core

#endif
