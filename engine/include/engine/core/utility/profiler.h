#pragma once

#ifdef _DEBUG

#include <chrono>
#include <map>
#include <mutex>
#include <string>
#include <string_view>


namespace core {

class Profiler
{
public:
	using Timings = std::map<std::string, double, std::less<>>;

	struct Snapshot
	{
		Timings cpu;
		Timings gpu;
	};

	static void recordCpu(std::string_view name, double milliseconds)
	{
		Profiler& profiler = get();
		const std::lock_guard<std::mutex> lock(profiler.mutex_);
		profiler.timings_.cpu.insert_or_assign(std::string(name), milliseconds);
	}

	static void recordGpu(std::string_view name, double milliseconds)
	{
		Profiler& profiler = get();
		const std::lock_guard<std::mutex> lock(profiler.mutex_);
		profiler.timings_.gpu.insert_or_assign(std::string(name), milliseconds);
	}

	static Snapshot getSnapshot()
	{
		Profiler& profiler = get();
		const std::lock_guard<std::mutex> lock(profiler.mutex_);
		return profiler.timings_;
	}

private:
	static Profiler& get()
	{
		static Profiler profiler;
		return profiler;
	}

	std::mutex mutex_;
	Snapshot timings_;
};


class CpuProfileScope
{
public:
	explicit CpuProfileScope(std::string_view name)
		: name_(name)
		, start_(Clock::now())
	{}

	~CpuProfileScope()
	{
		const std::chrono::duration<double, std::milli> elapsed = Clock::now() - start_;
		Profiler::recordCpu(name_, elapsed.count());
	}

	CpuProfileScope(const CpuProfileScope&) = delete;
	CpuProfileScope& operator=(const CpuProfileScope&) = delete;

private:
	using Clock = std::chrono::steady_clock;

	std::string_view name_;
	Clock::time_point start_;
};

}  // namespace core

#define PROFILE_CPU(name) const core::CpuProfileScope cpu_profile_scope(name)
#define PROFILE_CPU_FUNCTION() PROFILE_CPU(__func__)

#else

#define PROFILE_CPU(name) ((void)0)
#define PROFILE_CPU_FUNCTION() ((void)0)

#endif
