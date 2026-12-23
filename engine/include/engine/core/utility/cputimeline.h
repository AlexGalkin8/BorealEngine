#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>


namespace core {

class CpuProfileScope;
class JobTimeline;


class CpuTimeline
{
public:
	using Clock = std::chrono::steady_clock;

	enum class EZoneKind
	{
		kScope,
		kJobScheduled,
		kJobExecution,
		kJobWait,
	};

	struct Zone
	{
		std::string name;
		Clock::time_point begin;
		Clock::time_point end;
		size_t depth = 0;
		EZoneKind kind = EZoneKind::kScope;
		uint64_t job_id = 0;
	};

	struct Track
	{
		uint64_t thread_id;
		std::string name;
		std::vector<Zone> zones;
		std::string group;
		uint32_t index_in_group = 0;
	};

	struct Frame
	{
		uint64_t number = 0;
		Clock::time_point begin;
		Clock::time_point end;
		std::vector<Track> tracks;
		bool truncated = false;
	};

	// Register the current thread for its lifetime, optionally placing it in an ordered group.
	static void setThreadName(std::string_view name, std::string_view group = {}, uint32_t index_in_group = 0);
	static std::shared_ptr<const Frame> getLatestFrame();
	static std::string_view currentThreadName() { return thread_.name; }

private:
	friend class CpuProfileScope;
	friend class CpuTimelineFrameScope;
	friend class JobTimeline;

	struct ThreadRegistration
	{
		~ThreadRegistration();
		std::string name;

		uint64_t id = 0;
	};

	static bool canRecordZone() { return recording_.load(std::memory_order_relaxed) && thread_.id != 0; }
	static bool beginZone(std::string_view name, Clock::time_point begin, EZoneKind kind, uint64_t job_id);
	static void endZone(Clock::time_point end);
	static void recordJobEvent(std::string_view name, Clock::time_point begin, Clock::time_point end, EZoneKind kind, uint64_t job_id);
	static void beginFrame();
	static void endFrame(bool completed);

private:
	inline static std::atomic<bool> recording_ = false;
	static thread_local ThreadRegistration thread_;
};


class CpuTimelineFrameScope
{
public:
	explicit CpuTimelineFrameScope(bool capture);
	~CpuTimelineFrameScope();

	void complete() { completed_ = true; }

	CpuTimelineFrameScope(const CpuTimelineFrameScope&) = delete;
	CpuTimelineFrameScope& operator=(const CpuTimelineFrameScope&) = delete;

private:
	bool capture_;
	bool completed_ = false;
};

}  // namespace core
