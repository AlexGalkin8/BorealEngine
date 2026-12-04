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
	kPersistent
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
	DebugStat(std::string_view group, std::string_view name, EDebugStatType type);

private:
	const std::string group_;
	const std::string name_;
	const EDebugStatType type_;
	std::atomic<int64_t> value_ = 0;
	int64_t frame_value_ = 0;
};


class DebugStats final
{
public:
	// The returned handle stays valid as further statistics are registered.
	static DebugStat& registerStat(std::string_view group, std::string_view name, EDebugStatType type);

	// Publish frame counters after the current frame's producers finish reporting their updates.
	static void endFrame();
	static std::vector<DebugStatSample> getSnapshot();
};

}  // namespace core

#endif // BOREAL_DEPLOY
