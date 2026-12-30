#include "../../source/engine/source/renderthread.hpp"

#include <chrono>
#include <iostream>
#include <semaphore>
#include <stdexcept>


int main()
{
	using namespace std::chrono_literals;
	engine::RenderThread thread;
	std::binary_semaphore started{ 0 };
	std::binary_semaphore updated{ 0 };
	const auto main = std::this_thread::get_id();
	std::thread::id worker;
	int simulation = 1;
	int rendered = 0;
	bool overlapped = false;

	// Both sides must run concurrently, but recording can only read the captured value.
	thread.render([&, snapshot = simulation]
	{
		worker = std::this_thread::get_id();
		started.release();
		if (updated.try_acquire_for(5s)) rendered = snapshot;
	}, [&]
	{
		overlapped = started.try_acquire_for(5s);
		++simulation;
		updated.release();
	});
	if (!overlapped || worker == main || rendered != 1 || simulation != 2) return 1;

	// Early device access may join the work before the ordinary end of scope.
	thread.render([&] { rendered = 2; }, [&]
	{
		thread.wait();
		if (rendered != 2) throw std::runtime_error("early join did not publish the result");
	});

	try
	{
		thread.render([] { throw std::runtime_error("record"); }, [] {});
		return 2;
	}
	catch (const std::runtime_error&) {}

	try
	{
		thread.render([&] { rendered = 3; }, [] { throw std::runtime_error("update"); });
		return 3;
	}
	catch (const std::runtime_error&) {}
	if (rendered != 3) return 4;

#ifndef BOREAL_DEBUG
	// A nested request must not overwrite the outer callback or consume its completion signal.
	std::binary_semaphore entered{ 0 }, finish{ 0 };
	bool outer = false;
	bool nested = false;
	thread.render([&]
	{
		entered.release();
		outer = finish.try_acquire_for(5s);
	}, [&]
	{
		entered.acquire();
		thread.render([&] { nested = true; }, [] {});
		finish.release();
	});
	if (!outer || nested) return 6;
#endif

	for (int tick = 4; tick <= 1000; ++tick)
	{
		thread.render([&, tick] { rendered = std::this_thread::get_id() == worker ? tick : 0; }, [] {});
		if (rendered != tick) return 5;
	}
	std::cout << "Render thread check passed\n";
}
