#pragma once

#include <engine/platform/framepacer.h>

#include <algorithm>
#include <chrono>


namespace platform::internal {

// Preserve the phase across small wake-up errors. After a stall, give the next frame a full interval.
constexpr std::chrono::steady_clock::time_point nextFrameDeadline(std::chrono::steady_clock::time_point deadline,
	std::chrono::steady_clock::time_point now, std::chrono::nanoseconds interval)
{
	const auto tolerance = (std::min)(interval / 8, std::chrono::nanoseconds{ 2'000'000 });
	if (deadline == std::chrono::steady_clock::time_point{} || now - deadline > tolerance)
	{
		return now + interval;
	}
	return deadline + interval;
}


// Keep Present away from the boundary where a small wake-up error costs a whole refresh.
// Only steer the phase when the requested interval spans a whole number of refreshes.
constexpr std::chrono::nanoseconds refreshCorrection(std::chrono::steady_clock::time_point deadline,
	std::chrono::nanoseconds interval, DisplayRefresh previous, DisplayRefresh current)
{
	using namespace std::chrono_literals;

	const auto elapsed = current.time - previous.time;
	const uint32_t count = current.count - previous.count;
	if (previous.time == std::chrono::steady_clock::time_point{} || elapsed <= 2500us || elapsed >= 250ms ||
		count == 0 || count > 256 || deadline <= current.time)
	{
		return 0ns;
	}

	const auto measured = elapsed / count;
	if (measured < 1ms) return 0ns;
	const auto multiple = (interval + measured / 2) / measured;
	if (multiple < 1 || multiple > 64 || std::chrono::abs(interval - measured * multiple) > interval / 200) return 0ns;

	// Leave room for flip processing, then target the middle of the refresh window.
	constexpr auto kFlipAllowance = 1250us;
	constexpr auto kMaxStep = 250'000ns;
	const auto period = interval / multiple;
	const auto phase = deadline - current.time + period / 2 + kFlipAllowance;
	const auto error = ((phase + period / 2) / period) * period - phase;
	return std::clamp(error / 4, -kMaxStep, kMaxStep);
}

}  // namespace platform::internal
