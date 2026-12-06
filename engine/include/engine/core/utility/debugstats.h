#pragma once

#ifndef BOREAL_DEPLOY

#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>


namespace core {

enum class EDebugStatType
{
	kFrameCounter,
	kPersistent,
	kMemory
};


struct DebugStatSample
{
	std::string group;
	std::string name;
	EDebugStatType type = EDebugStatType::kFrameCounter;
	int64_t value = 0;
};


class DebugStat final
{
	friend class DebugStats;

public:
	void add(int64_t amount);
	void set(int64_t value);

private:
	DebugStat(std::string_view group, std::string_view name, EDebugStatType type, const char* plot_name);

private:
	const std::string group_;
	const std::string name_;
	const EDebugStatType type_;
	const char* const plot_name_;
	std::atomic<int64_t> value_ = 0;
	int64_t frame_value_ = 0;
};


class DebugStats final
{
public:
	// The handle is stable. Use a string literal for an optional profiler plot name.
	static DebugStat& registerStat(std::string_view group, std::string_view name, EDebugStatType type, const char* plot_name = nullptr);

	// Publish frame counters after the current frame's producers finish reporting their updates.
	static void endFrame();
	static std::vector<DebugStatSample> getSnapshot();
};

}  // namespace core

#endif // BOREAL_DEPLOY
