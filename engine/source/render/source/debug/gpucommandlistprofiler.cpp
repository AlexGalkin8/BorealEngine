#include "debug/gpucommandlistprofiler.hpp"

#include <engine/core/utility/assert.h>
#include <engine/core/utility/profiler.h>
#include <engine/core/utility/profilerinterface.h>
#include <engine/render/debug/gpuprofiler.h>
#include <engine/render/shaderdiagnostics.h>

#include <array>
#include <utility>


namespace render {

GpuTimingSubmission::~GpuTimingSubmission()
{
	if (frame_) frame_->completeList();
}


void GpuTimingSubmission::submit(std::shared_ptr<core::GpuFrameDiagnostics> frame)
{
	ASSERT_MSG_RETURN_VOID(!frame_, "Previous timestamp readback is still pending");
	frame_ = std::move(frame);
	if (frame_) frame_->submitList();
}


void GpuCommandListProfiler::beginRecording(ICommandList& commands, core::IProfiler* profiler, bool record_debug_groups, bool record_list_time)
{
	const uint64_t capture_id = profiler ? profiler->getCaptureId() : 0;
	const bool record_local_timings = core::Profiler::isLocalTimingEnabled();
	const bool record_timestamps = record_local_timings || capture_id != 0;
	if (!commands.gpu_profiler_ && (record_timestamps || record_debug_groups || record_list_time))
	{
		commands.gpu_profiler_ = std::make_unique<GpuCommandListProfiler>();
	}
	if (!commands.gpu_profiler_)
	{
		return;
	}

	GpuCommandListProfiler& recording = *commands.gpu_profiler_;
	recording.timings_.clear();
	recording.graph_time_.reset();
	recording.profiler_ = profiler;
	recording.capture_id_ = capture_id;
	recording.cpu_thread_ = capture_id ? profiler->getCpuThread() : 0;
	recording.record_debug_groups_ = record_debug_groups;
	recording.record_local_timings_ = record_local_timings;
	recording.local_frame_ = record_local_timings ? core::GpuTimingFrameScope::getCurrent() : nullptr;
	recording.record_timestamps_ = record_timestamps || record_list_time;
	recording.automatic_zone_id_ = beginZone(commands, commands.getName());
	recording.record_timestamps_ = record_timestamps;
}


void GpuCommandListProfiler::trackGraphList(ICommandList& commands, std::shared_ptr<GraphRecording::ListTiming> milliseconds)
{
	if (commands.gpu_profiler_ && commands.gpu_profiler_->local_frame_ && !commands.gpu_profiler_->timings_.empty())
	{
		commands.gpu_profiler_->graph_time_ = std::move(milliseconds);
	}
}


void GpuCommandListProfiler::endRecording(ICommandList& commands)
{
	if (!commands.gpu_profiler_)
	{
		return;
	}
	GpuCommandListProfiler& recording = *commands.gpu_profiler_;
	[[maybe_unused]] const size_t expected_count = recording.automatic_zone_id_ != 0 ? 1 : 0;
	ASSERT_MSG(recording.active_zones_.size() == expected_count, "GPU profile scopes must end before submitting the command list");
	while (!recording.active_zones_.empty())
	{
		endZone(commands, recording.active_zones_.back().id);
	}
	recording.automatic_zone_id_ = 0;
}


void GpuCommandListProfiler::recordSubmissionOrder(ICommandList& commands)
{
	if (commands.gpu_profiler_ && commands.gpu_profiler_->record_local_timings_)
	{
		auto& recording = *commands.gpu_profiler_;
		if (!recording.timings_.empty()) recording.submission_.submit(std::move(recording.local_frame_));
		for (Timing& timing : recording.timings_)
		{
			timing.order = core::Profiler::nextTimingOrder();
		}
	}
}


void GpuCommandListProfiler::collect(ICommandList& commands, const core::GpuQueueTiming& queue, std::span<const uint64_t> timestamps,
	uint64_t timestamp_frequency)
{
	if (!commands.gpu_profiler_)
	{
		return;
	}
	GpuCommandListProfiler& recording = *commands.gpu_profiler_;
	const GpuTimingSubmission submission = std::move(recording.submission_);
	const auto graph_time = std::move(recording.graph_time_);
	if (timestamps.empty()) return;
	core::GpuFrameDiagnostics* frame = submission.frame();
	std::array<core::GpuTimingSample, kMaxTimeQueries> samples;
	for (size_t index = 0; index < recording.timings_.size(); ++index)
	{
		const Timing& timing = recording.timings_[index];
		const size_t begin_index = static_cast<size_t>(timing.query.index) * 2;
		ASSERT_MSG_RETURN_VOID(begin_index + 1 < timestamps.size(), "Time query results are missing from the submitted command list");
		const uint64_t gpu_begin = timestamps[begin_index];
		const uint64_t gpu_end = timestamps[begin_index + 1];
		ASSERT_MSG_RETURN_VOID(gpu_end >= gpu_begin, "GPU end timestamp precedes begin timestamp");
		samples[index] = { timing.name, recording.capture_id_, timing.cpu_begin, timing.cpu_end, recording.cpu_thread_,
			gpu_begin, gpu_end, timing.parent_index };
		if (!timing.path.empty() && timestamp_frequency != 0)
		{
			const double milliseconds = 1000.0 * static_cast<double>(gpu_end - gpu_begin) / timestamp_frequency;
			// The automatic list zone already contains every nested GPU zone.
			if (index == 0 && graph_time)
			{
				graph_time->milliseconds = milliseconds;
				// Convert queue-local ticks to the common QPC timeline before merging overlapping lists.
				const auto& reference = queue.calibration;
				graph_time->calibrated = reference.cpu_ticks && queue.cpu_frequency;
				graph_time->begin_ms = 1000.0 * static_cast<double>(gpu_begin) / timestamp_frequency;
				if (graph_time->calibrated)
				{
					graph_time->begin_ms += 1000.0 * static_cast<double>(reference.cpu_ticks) / queue.cpu_frequency -
						1000.0 * static_cast<double>(reference.gpu_ticks) / timestamp_frequency;
				}
			}
			if (frame) frame->record(timing.path, milliseconds, timing.order);
			core::Profiler::recordGpu(timing.path, milliseconds, timing.order, frame ? frame->getId() : 0);
		}
	}

	const uint64_t capture_id = recording.capture_id_;
	if (!recording.timings_.empty() && capture_id != 0 && capture_id == queue.calibration.capture_id
		&& capture_id == recording.profiler_->getCaptureId())
	{
		recording.profiler_->recordGpuTimings(queue, std::span<const core::GpuTimingSample>(samples.data(), recording.timings_.size()));
	}
}


uint64_t GpuCommandListProfiler::beginZone(ICommandList& commands, std::string_view name)
{
	ASSERT_MSG_RETURN(commands.is_recording_, 0, "GPU profile scopes require a recording command list");
	if (!commands.gpu_profiler_ || name.empty())
	{
		return 0;
	}
	GpuCommandListProfiler& recording = *commands.gpu_profiler_;
	const TimeQuery query = recording.record_timestamps_ ? commands.beginTimeQuery() : TimeQuery{};
	if (!query.isValid() && !recording.record_debug_groups_)
	{
		return 0;
	}

	uint32_t timing_index = core::kNoGpuTimingParent;
	std::string zone_name(name);
	if (recording.record_debug_groups_)
	{
		commands.beginDebugGroup(zone_name.c_str());
	}
	if (query.isValid())
	{
		timing_index = static_cast<uint32_t>(recording.timings_.size());
		const int64_t cpu_begin = recording.capture_id_ ? recording.profiler_->getCpuTimestamp() : 0;
		recording.timings_.push_back({ std::move(zone_name), query, recording.active_timing_index_, cpu_begin });
		if (recording.record_local_timings_)
		{
			Timing& timing = recording.timings_.back();
			timing.path = timing.parent_index == core::kNoGpuTimingParent
				? (recording.local_frame_ ? "Deferred renderer/" + timing.name : core::CpuProfileScope::makeGpuPath(timing.name))
				: recording.timings_[timing.parent_index].path + '/' + timing.name;
		}
		recording.active_timing_index_ = timing_index;
	}

	const uint64_t zone_id = recording.next_zone_id_++;
	recording.active_zones_.push_back({ zone_id, timing_index });
	return zone_id;
}


void GpuCommandListProfiler::endZone(ICommandList& commands, uint64_t zone_id)
{
	ASSERT_MSG_RETURN_VOID(commands.is_recording_ && commands.gpu_profiler_, "GPU profile scopes must end while recording");
	GpuCommandListProfiler& recording = *commands.gpu_profiler_;
	ASSERT_MSG_RETURN_VOID(!recording.active_zones_.empty() && recording.active_zones_.back().id == zone_id,
		"GPU profile scopes must be closed in nesting order");
	const uint32_t timing_index = recording.active_zones_.back().timing_index;
	if (timing_index != core::kNoGpuTimingParent)
	{
		Timing& timing = recording.timings_[timing_index];
		commands.endTimeQuery(timing.query);
		if (recording.capture_id_ != 0)
		{
			timing.cpu_end = recording.profiler_->getCpuTimestamp();
		}
		recording.active_timing_index_ = timing.parent_index;
	}
	if (recording.record_debug_groups_)
	{
		commands.endDebugGroup();
	}
	recording.active_zones_.pop_back();
}


GpuProfileScope::GpuProfileScope(ICommandList& commands, std::string_view name)
	: commands_(commands)
	, zone_id_(GpuCommandListProfiler::beginZone(commands, name))
{
	CommandRecordingScope::pushZone(name);
}


GpuProfileScope::~GpuProfileScope()
{
	CommandRecordingScope::popZone();
	if (zone_id_ != 0)
	{
		GpuCommandListProfiler::endZone(commands_, zone_id_);
	}
}

}  // namespace render
