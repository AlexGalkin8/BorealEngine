#include <engine/platform/framepacer.h>

#include "frameschedule.hpp"

#include <windows.h>
#include <thread>


namespace platform {

FramePacer::FramePacer(uint32_t frames_per_second)
{
	if (frames_per_second != 0)
	{
		interval_ = std::chrono::nanoseconds{ 1'000'000'000 / frames_per_second };
		timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_MODIFY_STATE | SYNCHRONIZE);
	}
}


FramePacer::~FramePacer()
{
	if (timer_)
	{
		CloseHandle(timer_);
	}
}


void FramePacer::wait(DisplayRefresh refresh)
{
	using Clock = std::chrono::steady_clock;
	using namespace std::chrono_literals;

	if (interval_ == 0ns) return;

	auto now = Clock::now();
	if (now < deadline_)
	{
		deadline_ += internal::refreshCorrection(deadline_, interval_, previous_refresh_, refresh);
	}
	previous_refresh_ = refresh;
	if (now < deadline_)
	{
		// Sleep for most of the interval. Keep the final fraction independent of scheduler yields.
		const auto tail = (std::min)(interval_ / 8, 800'000ns);
		const auto sleep_time = deadline_ - now - tail;
		if (sleep_time > 0ns)
		{
			LARGE_INTEGER due{};
			due.QuadPart = -(std::max)(1LL, std::chrono::duration_cast<std::chrono::nanoseconds>(sleep_time).count() / 100);
			if (!timer_ || !SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE) || WaitForSingleObject(timer_, INFINITE) != WAIT_OBJECT_0)
			{
				std::this_thread::sleep_until(deadline_);
			}
		}

		while ((now = Clock::now()) < deadline_)
		{
			YieldProcessor();
		}
	}

	deadline_ = internal::nextFrameDeadline(deadline_, now, interval_);
}

}  // namespace platform
