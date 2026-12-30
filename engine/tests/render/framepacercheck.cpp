#include <engine/platform/framepacer.h>

#include "../../source/platform/source/frameschedule.hpp"

#include <chrono>
#include <cstdio>


namespace {

constexpr bool checkSchedule()
{
	using namespace std::chrono_literals;
	using platform::internal::nextFrameDeadline;
	constexpr auto interval = 1s / 30.0;
	constexpr auto period = std::chrono::duration_cast<std::chrono::nanoseconds>(interval);
	constexpr auto start = std::chrono::steady_clock::time_point{ 1s };
	auto deadline = nextFrameDeadline({}, start, period);
	if (deadline != start + period) return false;

	// Small scheduler errors must not accumulate into long-term drift.
	for (int frame = 0; frame < 300; ++frame)
	{
		deadline = nextFrameDeadline(deadline, deadline + 500us, period);
	}
	if (deadline != start + period * 301) return false;

	// Reproduce both late Presents from the original capped Sponza run.
	for (auto delay : { 15'743us, 22'172us, 5'000'000us })
	{
		const auto woke = deadline + delay;
		deadline = nextFrameDeadline(deadline, woke, period);
		if (deadline != woke + period) return false;
	}
	return nextFrameDeadline(deadline, deadline + 1ms, 4ms) == deadline + 5ms;
}

constexpr bool checkDisplayFeedback()
{
	using namespace std::chrono_literals;
	using platform::internal::refreshCorrection;
	constexpr auto interval = 33'333'333ns;
	constexpr auto start = std::chrono::steady_clock::time_point{ 1s };
	constexpr platform::DisplayRefresh previous{ start, 100 };
	constexpr platform::DisplayRefresh current{ start + interval, 112 };
	constexpr auto refresh_period = interval / 12;
	constexpr auto target = current.time + refresh_period * 12 - refresh_period / 2 - 1250us;

	if (refreshCorrection(target, interval, previous, current) != 0ns) return false;
	if (refreshCorrection(target + 400us, interval, previous, current) != -100us) return false;
	if (refreshCorrection(target - 400us, interval, previous, current) != 100us) return false;
	if (refreshCorrection(target + 1200us, interval, previous, current) != -250us) return false;

	// Missing, stale, disjoint or non-divisible display clocks leave the timer alone.
	constexpr auto due = target + 400us;
	if (refreshCorrection(due, interval, {}, current) != 0ns) return false;
	if (refreshCorrection(due, interval, current, current) != 0ns) return false;
	if (refreshCorrection(due, interval, current, previous) != 0ns) return false;
	if (refreshCorrection(due, interval, previous, { start + 34'722'222ns, 105 }) != 0ns) return false;
	return true;
}


static_assert(checkSchedule());
static_assert(checkDisplayFeedback());

}  // namespace


int main()
{
	platform::FramePacer off(0);
	if (off.isEnabled()) return 1;
	off.wait();

	platform::FramePacer pacer(30);
	if (!pacer.isEnabled()) return 2;
	const auto start = std::chrono::steady_clock::now();
	pacer.wait();
	pacer.wait();
	if (std::chrono::steady_clock::now() - start < std::chrono::milliseconds(33)) return 3;
	std::puts("Frame pacing OK");
	return 0;
}
