#pragma once

#include "framediagnostics.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>

#ifdef BOREAL_PROFILING
#include <atomic>
#include <map>
#include <memory>
#include <utility>
#include <mutex>
#include <string>
#include <string_view>

#include "cputimeline.h"
#include "profilerinterface.h"
#endif


namespace core {

class TimingStatistics
{
public:
	using Clock = std::chrono::steady_clock;

	void add(float value, Clock::time_point now = Clock::now())
	{
		const float elapsed = std::chrono::duration<float>(now - last_sample_).count();
		if (!has_sample_ || elapsed > kExpirySeconds)
		{
			latest_weight_ = 1.0f;
			average_ = value;
			maximum_ = value;
		}
		else
		{
			latest_weight_ = std::sqrt(std::clamp(elapsed / kAverageWindowSeconds, 0.0f, 1.0f));
			average_ += (value - average_) * latest_weight_;
			maximum_ = std::max(maximum_, value);
		}
		latest_ = value;
		last_sample_ = now;
		has_sample_ = true;
	}

	// Repeated GPU zones form one frame sample. Preserve its original smoothing weight.
	void extendLatest(float delta)
	{
		latest_ += delta;
		average_ += delta * latest_weight_;
		maximum_ = std::max(maximum_, latest_);
	}

	void resetMaximum() { maximum_ = latest_; }

	float getLatest() const { return latest_; }
	float getAverage() const { return average_; }
	float getMaximum() const { return maximum_; }
	bool isActive(Clock::time_point now) const { return has_sample_ && now - last_sample_ < std::chrono::duration<float>(kActiveSeconds); }
	bool isExpired(Clock::time_point now) const { return has_sample_ && now - last_sample_ > std::chrono::duration<float>(kExpirySeconds); }

private:
	static constexpr float kAverageWindowSeconds = 2.0f;
	static constexpr float kActiveSeconds = 0.5f;
	static constexpr float kExpirySeconds = 4.0f;
	Clock::time_point last_sample_;
	float latest_ = 0.0f;
	float latest_weight_ = 1.0f;
	float average_ = 0.0f;
	float maximum_ = 0.0f;
	bool has_sample_ = false;
};


#ifdef BOREAL_PROFILING

class Profiler
{
public:
	struct Timing
	{
		TimingStatistics statistics;
		uint64_t order = 0;
		uint64_t gpu_frame = 0;
	};

	using Timings = std::map<std::string, Timing, std::less<>>;

	struct Snapshot
	{
		Timings cpu;
		Timings gpu;
	};

	static bool isLocalTimingEnabled() { return local_timing_enabled_.load(std::memory_order_relaxed); }

	static void setLocalTimingEnabled(bool enabled) { local_timing_enabled_.store(enabled, std::memory_order_relaxed); }

	static uint64_t nextTimingOrder()
	{
		static std::atomic<uint64_t> next_order{0};
		return next_order.fetch_add(1, std::memory_order_relaxed);
	}

	static void recordCpu(std::string_view name, double milliseconds, uint64_t order)
	{
		if (!isLocalTimingEnabled())
		{
			return;
		}
		Profiler& profiler = get();
		const std::lock_guard<std::mutex> lock(profiler.mutex_);
		recordTiming(profiler.timings_.cpu, name, milliseconds, order);
	}

	static void recordGpu(std::string_view name, double milliseconds, uint64_t order, uint64_t frame)
	{
		if (!isLocalTimingEnabled())
		{
			return;
		}
		Profiler& profiler = get();
		const std::lock_guard<std::mutex> lock(profiler.mutex_);
		Timing& timing = profiler.timings_.gpu[std::string(name)];
		if (frame && frame < timing.gpu_frame) return;
		if (frame && frame == timing.gpu_frame)
		{
			timing.statistics.extendLatest(static_cast<float>(milliseconds));
			return;
		}
		timing.statistics.add(static_cast<float>(milliseconds));
		timing.order = order;
		timing.gpu_frame = frame;
	}

	static Snapshot getSnapshot()
	{
		Profiler& profiler = get();
		const std::lock_guard<std::mutex> lock(profiler.mutex_);
		const TimingStatistics::Clock::time_point now = TimingStatistics::Clock::now();
		const auto expired = [now](const Timings::value_type& entry) { return entry.second.statistics.isExpired(now); };
		std::erase_if(profiler.timings_.cpu, expired);
		std::erase_if(profiler.timings_.gpu, expired);
		return profiler.timings_;
	}

private:
	static Timing& recordTiming(Timings& timings, std::string_view name, double milliseconds, uint64_t order)
	{
		Timing& timing = timings[std::string(name)];
		timing.statistics.add(static_cast<float>(milliseconds));
		timing.order = std::max(timing.order, order);
		return timing;
	}

	static Profiler& get()
	{
		static Profiler profiler;
		return profiler;
	}

#ifdef BOREAL_DEBUG
	inline static std::atomic<bool> local_timing_enabled_{true};
#else
	inline static std::atomic<bool> local_timing_enabled_{false};
#endif

	std::mutex mutex_;
	Snapshot timings_;
};


// Command lists keep the frame alive until their timestamps arrive, even after a newer frame completes.
class GpuFrameDiagnostics final
{
public:
	explicit GpuFrameDiagnostics(FrameId id) : id_(id) {}

	FrameId getId() const { return id_; }
	void submitList() { ++pending_; }
	void completeList() { --pending_; }

	void record(std::string_view path, double milliseconds, uint64_t order)
	{
		const std::lock_guard lock(mutex_);
		auto& timing = snapshot_.gpu[std::string(path)];
		if (timing.gpu_frame)
		{
			timing.statistics.extendLatest(static_cast<float>(milliseconds));
			timing.order = std::min(order, timing.order);
			return;
		}
		timing.gpu_frame = id_;
		timing.order = order;
		timing.statistics.add(static_cast<float>(milliseconds));
	}

	// Called only after the render thread has published the graph and submitted all its lists.
	const Profiler::Snapshot* tryRead() const { return pending_.load() == 0 ? &snapshot_ : nullptr; }

private:
	const FrameId id_;
	std::atomic<size_t> pending_{0};
	std::mutex mutex_;
	Profiler::Snapshot snapshot_;
};


class GpuTimingFrameScope
{
public:
	GpuTimingFrameScope()
		: previous_(std::exchange(current_, Profiler::isLocalTimingEnabled()
			? std::make_shared<GpuFrameDiagnostics>(FrameDiagnostics::currentOrNext()) : nullptr))
	{
	}

	~GpuTimingFrameScope() { current_ = std::move(previous_); }

	static const std::shared_ptr<GpuFrameDiagnostics>& getCurrent() { return current_; }

	GpuTimingFrameScope(const GpuTimingFrameScope&) = delete;
	GpuTimingFrameScope& operator=(const GpuTimingFrameScope&) = delete;

private:
	inline static thread_local std::shared_ptr<GpuFrameDiagnostics> current_;
	std::shared_ptr<GpuFrameDiagnostics> previous_;
};


class CpuProfileScope
{
public:
	explicit CpuProfileScope(std::string_view name, CpuTimeline::EZoneKind kind, uint64_t job_id)
		: record_timing_(Profiler::isLocalTimingEnabled())
	{
		const bool capture_zone = CpuTimeline::canRecordZone();
		if (!record_timing_ && !capture_zone)
		{
			return;
		}
		if (record_timing_)
		{
			path_ = makePath(name);
			parent_ = current_scope_;
			order_ = Profiler::nextTimingOrder();
			current_scope_ = this;
		}
		start_ = Clock::now();
		record_timeline_ = capture_zone && CpuTimeline::beginZone(name, start_, kind, job_id);
	}

	~CpuProfileScope()
	{
		if (!record_timing_ && !record_timeline_)
		{
			return;
		}
		const Clock::time_point end = Clock::now();
		if (record_timeline_)
		{
			CpuTimeline::endZone(end);
		}
		if (record_timing_)
		{
			const std::chrono::duration<double, std::milli> elapsed = end - start_;
			current_scope_ = parent_;
			Profiler::recordCpu(path_, elapsed.count(), order_);
		}
	}

	static std::string makePath(std::string_view name)
	{
		std::string path;
		if (current_scope_)
		{
			path = current_scope_->path_;
			path += '/';
		}
		path += name;
		return path;
	}

	static std::string makeGpuPath(std::string_view name)
	{
		if (current_scope_)
		{
			const std::string& path = current_scope_->path_;
			const std::string_view scope_name = std::string_view(path).substr(path.find_last_of('/') + 1);
			if (scope_name == name)
			{
				return path;
			}
		}
		return makePath(name);
	}


	CpuProfileScope(const CpuProfileScope&) = delete;
	CpuProfileScope& operator=(const CpuProfileScope&) = delete;

private:
	using Clock = std::chrono::steady_clock;

	inline static thread_local const CpuProfileScope* current_scope_ = nullptr;
	std::string path_;
	const CpuProfileScope* parent_ = nullptr;
	Clock::time_point start_;
	uint64_t order_ = 0;
	const bool record_timing_;
	bool record_timeline_ = false;
};


class ProfileScope
{
public:
	explicit ProfileScope(std::string_view name, const std::source_location& location = std::source_location::current())
		: ProfileScope(name, 0, location)
	{}

	ProfileScope(std::string_view name, uint32_t callstack_depth, const std::source_location& location = std::source_location::current(),
		CpuTimeline::EZoneKind kind = CpuTimeline::EZoneKind::kScope, uint64_t job_id = 0)
		: profiler_(IProfiler::get())
		, zone_(profiler_ ? profiler_->beginCpuZone(name, location, callstack_depth) : IProfiler::CpuZone{})
		, local_scope_(name, kind, job_id)
	{}

	void setText(std::string_view text) const
	{
		if (zone_.active)
		{
			profiler_->setCpuZoneText(zone_, text);
		}
	}

	void setValue(uint64_t value) const
	{
		if (zone_.active)
		{
			profiler_->setCpuZoneValue(zone_, value);
		}
	}

	void setColor(uint32_t rgb) const
	{
		if (zone_.active)
		{
			profiler_->setCpuZoneColor(zone_, rgb);
		}
	}

	~ProfileScope()
	{
		if (zone_.active)
		{
			profiler_->endCpuZone(zone_);
		}
	}

	ProfileScope(const ProfileScope&) = delete;
	ProfileScope& operator=(const ProfileScope&) = delete;

private:
	IProfiler* profiler_;
	IProfiler::CpuZone zone_;
	CpuProfileScope local_scope_;
};

inline void markProfileFrame()
{
	IProfiler* profiler = IProfiler::get();
	if (profiler)
	{
		profiler->markFrame();
	}
}

#endif

}  // namespace core

#ifdef BOREAL_PROFILING
#define PROFILE_CPU(name) const core::ProfileScope cpu_profile_scope(name)
#define PROFILE_CPU_CALLSTACK(name, depth) const core::ProfileScope cpu_profile_scope(name, depth)
#define PROFILE_CPU_TEXT(text) cpu_profile_scope.setText(text)
#define PROFILE_CPU_VALUE(value) cpu_profile_scope.setValue(value)
#define PROFILE_CPU_COLOR(rgb) cpu_profile_scope.setColor(rgb)
#define PROFILE_FRAME() core::markProfileFrame()
#define PROFILE_GPU_TIMING_FRAME() const core::GpuTimingFrameScope gpu_timing_frame_scope

#else
#define PROFILE_CPU(name) ((void)0)
#define PROFILE_CPU_CALLSTACK(name, depth) ((void)0)
#define PROFILE_CPU_TEXT(text) ((void)0)
#define PROFILE_CPU_VALUE(value) ((void)0)
#define PROFILE_CPU_COLOR(rgb) ((void)0)
#define PROFILE_FRAME() ((void)0)
#define PROFILE_GPU_TIMING_FRAME() ((void)0)

#endif

#define PROFILE_CPU_FUNCTION() PROFILE_CPU(__func__)
