#include <engine/core/utility/debugstats.h>

#ifndef BOREAL_DEPLOY

#include <engine/core/utility/assert.h>

#ifdef BOREAL_PROFILING
#include <engine/core/utility/profilerinterface.h>
#endif

#include <algorithm>
#include <memory>
#include <mutex>
#include <utility>


namespace core {

namespace {

using StatName = std::pair<std::string_view, std::string_view>;


struct DebugStatRegistry
{
	std::mutex mutex;
	std::vector<std::unique_ptr<DebugStat>> stats;
};


DebugStatRegistry& getRegistry()
{
	static DebugStatRegistry registry;
	return registry;
}

}  // namespace


void DebugStat::add(int64_t amount)
{
	value_.fetch_add(amount, std::memory_order_relaxed);
}


void DebugStat::set(int64_t value)
{
	value_.store(value, std::memory_order_relaxed);
}


DebugStat::DebugStat(std::string_view group, std::string_view name, EDebugStatType type, const char* plot_name)
	: group_(group)
	, name_(name)
	, type_(type)
	, plot_name_(plot_name)
{}


DebugStat& DebugStats::registerStat(std::string_view group, std::string_view name, EDebugStatType type, const char* plot_name)
{
	DebugStatRegistry& registry = getRegistry();
	const std::lock_guard<std::mutex> lock(registry.mutex);
	const StatName key(group, name);
	const auto position = std::lower_bound(registry.stats.begin(), registry.stats.end(), key,
		[](const std::unique_ptr<DebugStat>& stat, const StatName& requested_name)
		{
			return StatName(stat->group_, stat->name_) < requested_name;
		});
	if (position != registry.stats.end() && (*position)->group_ == group && (*position)->name_ == name)
	{
		DebugStat& existing_stat = **position;
		ASSERT_MSG(existing_stat.type_ == type, "Debug statistic '%s/%s' was already registered with a different type",
			existing_stat.group_.c_str(), existing_stat.name_.c_str());
		return existing_stat;
	}

	return **registry.stats.insert(position, std::unique_ptr<DebugStat>(new DebugStat(group, name, type, plot_name)));
}


void DebugStats::endFrame()
{
	DebugStatRegistry& registry = getRegistry();
	const std::lock_guard<std::mutex> lock(registry.mutex);
#ifdef BOREAL_PROFILING
	IProfiler* profiler = IProfiler::get();
	const bool capture_active = profiler && profiler->getCaptureId() != 0;
#endif
	for (const std::unique_ptr<DebugStat>& stat : registry.stats)
	{
		if (stat->type_ == EDebugStatType::kFrameCounter)
		{
			stat->frame_value_ = stat->value_.exchange(0, std::memory_order_relaxed);
		}
#ifdef BOREAL_PROFILING
		if (capture_active && stat->plot_name_)
		{
			const int64_t value = stat->type_ == EDebugStatType::kFrameCounter ? stat->frame_value_ : stat->value_.load(std::memory_order_relaxed);
			profiler->recordPlot(stat->plot_name_, value);
		}
#endif
	}
}


std::vector<DebugStatSample> DebugStats::getSnapshot()
{
	DebugStatRegistry& registry = getRegistry();
	const std::lock_guard<std::mutex> lock(registry.mutex);
	std::vector<DebugStatSample> snapshot;
	snapshot.reserve(registry.stats.size());
	for (const std::unique_ptr<DebugStat>& stat : registry.stats)
	{
		const int64_t value = stat->type_ == EDebugStatType::kFrameCounter ? stat->frame_value_ : stat->value_.load(std::memory_order_relaxed);
		snapshot.push_back({ stat->group_, stat->name_, stat->type_, value });
	}
	return snapshot;
}

}  // namespace core

#endif // BOREAL_DEPLOY
