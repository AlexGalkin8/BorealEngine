#pragma once

#include <engine/core/utility/utility.h>

#include <chrono>
#include <cstdint>


namespace platform {

// Timestamp and sequence number of the same display refresh. A zero timestamp means unavailable.
struct DisplayRefresh
{
	std::chrono::steady_clock::time_point time{};
	uint32_t count = 0;
};


// Limits Present calls on the owning thread. A zero rate leaves presentation to the swap chain.
class FramePacer final : public utility::NonCopyable
{
public:
	explicit FramePacer(uint32_t frames_per_second);
	~FramePacer();

	bool isEnabled() const { return interval_.count() != 0; }
	void wait(DisplayRefresh refresh = {});

private:
	std::chrono::nanoseconds interval_{};
	std::chrono::steady_clock::time_point deadline_{};
	DisplayRefresh previous_refresh_{};
	void* timer_ = nullptr;
};

}  // namespace platform
