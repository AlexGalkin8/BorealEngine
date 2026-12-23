#include <engine/core/utility/cputimeline.h>

#include <engine/core/utility/assert.h>
#include <engine/core/utility/framediagnostics.h>

#include <algorithm>
#include <map>
#include <mutex>
#include <tuple>
#include <utility>


namespace core {

namespace {

constexpr size_t kMaxZonesPerFrame = 8192;

struct TrackCapture
{
	std::string name;
	std::vector<CpuTimeline::Zone> active;
	std::vector<CpuTimeline::Zone> finished;
	std::string group;
	uint32_t index_in_group = 0;
	bool retired = false;
};

struct TimelineCapture
{
	std::mutex mutex;
	std::map<uint64_t, TrackCapture> tracks;
	std::shared_ptr<const CpuTimeline::Frame> latest;
	CpuTimeline::Clock::time_point begin;
	uint64_t next_thread = 1;
	size_t zone_count = 0;
	bool truncated = false;
};

TimelineCapture& getCapture()
{
	static TimelineCapture capture;
	return capture;
}

}  // namespace


thread_local CpuTimeline::ThreadRegistration CpuTimeline::thread_;


CpuTimeline::ThreadRegistration::~ThreadRegistration()
{
	if (id == 0)
	{
		return;
	}
	TimelineCapture& capture = getCapture();
	const std::lock_guard lock(capture.mutex);
	const auto found = capture.tracks.find(id);
	ASSERT_MSG_RETURN_VOID(found != capture.tracks.end() && found->second.active.empty(), "CPU timeline thread exited with open zones");
	if (found->second.finished.empty())
	{
		capture.tracks.erase(found);
	}
	else
	{
		// Let the current frame publish already recorded zones before removing the track.
		found->second.retired = true;
	}
}


void CpuTimeline::setThreadName(std::string_view name, std::string_view group, uint32_t index_in_group)
{
	TimelineCapture& capture = getCapture();
	const std::lock_guard lock(capture.mutex);
	if (thread_.id == 0)
	{
		thread_.id = capture.next_thread++;
	}
	TrackCapture& track = capture.tracks[thread_.id];
	thread_.name = name;
	track.name = name;
	track.group = group;
	track.index_in_group = index_in_group;
}


std::shared_ptr<const CpuTimeline::Frame> CpuTimeline::getLatestFrame()
{
	TimelineCapture& capture = getCapture();
	const std::lock_guard lock(capture.mutex);
	return capture.latest;
}


bool CpuTimeline::beginZone(std::string_view name, Clock::time_point begin, EZoneKind kind, uint64_t job_id)
{
	TimelineCapture& capture = getCapture();
	const std::lock_guard lock(capture.mutex);
	if (!canRecordZone())
	{
		return false;
	}
	if (capture.zone_count >= kMaxZonesPerFrame)
	{
		capture.truncated = true;
		return false;
	}

	TrackCapture& track = capture.tracks.find(thread_.id)->second;
	track.active.push_back({ std::string(name), std::max(begin, capture.begin), {}, track.active.size(), kind, job_id });
	++capture.zone_count;
	return true;
}


void CpuTimeline::endZone(Clock::time_point end)
{
	TimelineCapture& capture = getCapture();
	const std::lock_guard lock(capture.mutex);
	const auto found = capture.tracks.find(thread_.id);
	ASSERT_MSG_RETURN_VOID(found != capture.tracks.end() && !found->second.active.empty(), "CPU timeline zone has no matching begin");
	TrackCapture& track = found->second;
	Zone zone = std::move(track.active.back());
	track.active.pop_back();
	if (recording_.load(std::memory_order_relaxed) && end > capture.begin)
	{
		zone.begin = std::max(zone.begin, capture.begin);
		zone.end = end;
		track.finished.push_back(std::move(zone));
	}
}


void CpuTimeline::recordJobEvent(std::string_view name, Clock::time_point begin, Clock::time_point end, EZoneKind kind, uint64_t job_id)
{
	TimelineCapture& capture = getCapture();
	const std::lock_guard lock(capture.mutex);
	if (!canRecordZone() || end < capture.begin)
	{
		return;
	}
	if (capture.zone_count >= kMaxZonesPerFrame)
	{
		capture.truncated = true;
		return;
	}

	TrackCapture& track = capture.tracks.find(thread_.id)->second;
	track.finished.push_back({ std::string(name), std::max(begin, capture.begin), end, track.active.size(), kind, job_id });
	++capture.zone_count;
}


void CpuTimeline::beginFrame()
{
	if (thread_.id == 0)
	{
		setThreadName("Main Thread");
	}
	TimelineCapture& capture = getCapture();
	const std::lock_guard lock(capture.mutex);
	capture.begin = Clock::now();
	capture.zone_count = 0;
	for (const auto& [id, track] : capture.tracks)
	{
		capture.zone_count += track.active.size();
	}
	capture.truncated = false;
	recording_.store(true, std::memory_order_relaxed);
}


void CpuTimeline::endFrame(bool completed)
{
	TimelineCapture& capture = getCapture();
	const std::lock_guard lock(capture.mutex);
	const Clock::time_point end = Clock::now();
	recording_.store(false, std::memory_order_relaxed);

	if (completed)
	{
		auto frame = std::make_shared<Frame>();
		frame->number = FrameDiagnostics::currentOrNext();
		frame->begin = capture.begin;
		frame->end = end;
		frame->truncated = capture.truncated;
		for (auto& [id, track] : capture.tracks)
		{
			Track& output = frame->tracks.emplace_back(Track{ id, track.name, std::move(track.finished), track.group, track.index_in_group });
			for (const Zone& active : track.active)
			{
				Zone& clipped = output.zones.emplace_back(active);
				clipped.begin = std::max(active.begin, frame->begin);
				clipped.end = end;
			}
			std::ranges::sort(output.zones, [](const Zone& left, const Zone& right)
			{
				return std::tie(left.begin, left.depth) < std::tie(right.begin, right.depth);
			});
		}
		std::ranges::sort(frame->tracks, [](const Track& left, const Track& right)
		{
			return std::tie(left.group, left.index_in_group, left.thread_id) < std::tie(right.group, right.index_in_group, right.thread_id);
		});
		const auto main = std::ranges::find(frame->tracks, thread_.id, &Track::thread_id);
		if (main != frame->tracks.end())
		{
			std::rotate(frame->tracks.begin(), main, main + 1);
		}
		capture.latest = std::move(frame);
	}

	for (auto& [id, track] : capture.tracks)
	{
		track.finished.clear();
	}
	std::erase_if(capture.tracks, [](const auto& entry) { return entry.second.retired; });
}


CpuTimelineFrameScope::CpuTimelineFrameScope(bool capture)
	: capture_(capture)
{
	if (capture_)
	{
		CpuTimeline::beginFrame();
	}
}


CpuTimelineFrameScope::~CpuTimelineFrameScope()
{
	if (capture_)
	{
		CpuTimeline::endFrame(completed_);
	}
}

}  // namespace core
