#pragma once

#include "interface/commandlist.h"
#include <engine/render/passmapresources.h>

#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>


namespace core {
class IProfiler;
class GpuFrameDiagnostics;
struct GpuQueueTiming;
}  // namespace core


namespace render {

// A submitted list must retire its frame even if the timestamp readback fails.
class GpuTimingSubmission final
{
public:
	GpuTimingSubmission() = default;
	GpuTimingSubmission(GpuTimingSubmission&&) noexcept = default;
	~GpuTimingSubmission();

	void submit(std::shared_ptr<core::GpuFrameDiagnostics> frame);
	core::GpuFrameDiagnostics* frame() const { return frame_.get(); }

private:
	std::shared_ptr<core::GpuFrameDiagnostics> frame_;
};


class GpuCommandListProfiler final
{
public:
	static void beginRecording(ICommandList& commands, core::IProfiler* profiler, bool record_debug_groups, bool record_list_time);
	static void trackGraphList(ICommandList& commands, std::shared_ptr<GraphRecording::ListTiming> milliseconds);
	static void endRecording(ICommandList& commands);
	static void recordSubmissionOrder(ICommandList& commands);
	// Pass an empty span when the timestamps could not be mapped.
	static void collect(ICommandList& commands, const core::GpuQueueTiming& queue, std::span<const uint64_t> timestamps,
		uint64_t timestamp_frequency);

	static uint64_t beginZone(ICommandList& commands, std::string_view name);
	static void endZone(ICommandList& commands, uint64_t zone_id);

private:
	struct Timing
	{
		std::string name;
		TimeQuery query;
		uint32_t parent_index;
		int64_t cpu_begin;
		int64_t cpu_end = 0;
		std::string path;
		uint64_t order = 0;
	};

	struct ActiveZone
	{
		uint64_t id;
		uint32_t timing_index;
	};

private:
	std::vector<Timing> timings_;
	std::vector<ActiveZone> active_zones_;
	core::IProfiler* profiler_ = nullptr;
	uint64_t capture_id_ = 0;
	std::shared_ptr<core::GpuFrameDiagnostics> local_frame_;
	GpuTimingSubmission submission_;
	std::shared_ptr<GraphRecording::ListTiming> graph_time_;
	uint64_t automatic_zone_id_ = 0;
	uint64_t next_zone_id_ = 1;
	uint32_t cpu_thread_ = 0;
	uint32_t active_timing_index_ = UINT32_MAX;
	bool record_timestamps_ = false;
	bool record_local_timings_ = false;
	bool record_debug_groups_ = false;
};

}  // namespace render
