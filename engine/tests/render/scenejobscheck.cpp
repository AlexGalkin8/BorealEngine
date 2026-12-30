#include <engine/core/jobs/jobmanager.h>

#include <array>
#include <chrono>
#include <cstdio>
#include <memory>
#include <semaphore>
#include <thread>


namespace {

bool checkConcurrentShutdown()
{
	using namespace std::chrono_literals;
	std::binary_semaphore started{ 0 }, resume{ 0 }, second_started{ 0 }, second_returned{ 0 };
	auto jobs = core::JobManager::create(1);
	const auto blocked = jobs->schedule("Hold worker", [&]
	{
		started.release();
		resume.acquire();
	});
	const auto dependent = jobs->schedule("Drain dependent", [] {}, std::array{ blocked });
	started.acquire();

	bool first_drained = false;
	std::thread first([&]
	{
		jobs->shutdown();
		first_drained = dependent.succeeded();
	});

	// A rejected probe confirms that shutdown has closed the queue while the worker is still blocked.
	const auto deadline = std::chrono::steady_clock::now() + 5s;
	while (std::chrono::steady_clock::now() < deadline && jobs->schedule("Probe", [] {})) std::this_thread::sleep_for(1ms);
	const bool rejected = !jobs->schedule("Late", [] {}) && !jobs->scheduleChecked("Late checked", [] { return true; });
	bool second_drained = false;
	std::thread second([&]
	{
		second_started.release();
		jobs->shutdown();
		second_drained = dependent.succeeded();
		second_returned.release();
	});
	second_started.acquire();
	const bool returned_early = second_returned.try_acquire_for(100ms);
	resume.release();
	first.join();
	second.join();
	return rejected && !returned_early && first_drained && second_drained;
}

}  // namespace


int main()
{
	using core::JobHandle;
	if (JobHandle{}.succeeded()) return 1;

	// Keep the first job pending until the entire dependency chain is registered.
	std::binary_semaphore fail_texture{ 0 };
	std::binary_semaphore finish_mesh{ 0 };
	bool uploaded = false;
	bool activated = false;
	bool mesh_ready = false;
	auto jobs = core::JobManager::create(1);
	auto payload = std::make_shared<int>(17);
	std::weak_ptr<int> retained = payload;
	const JobHandle texture = jobs->scheduleChecked("Texture", [&]
	{
		fail_texture.acquire();
		return false;
	});
	const JobHandle mesh = jobs->scheduleChecked("Mesh", [&]
	{
		finish_mesh.acquire();
		mesh_ready = true;
		return true;
	});
	const JobHandle upload = jobs->schedule("Upload", [&, payload] { uploaded = true; }, std::array{ texture, mesh });
	const JobHandle activate = jobs->schedule("Activate", [&] { activated = true; }, std::array{ upload });
	payload.reset();

	fail_texture.release();
	texture.wait();
	const bool waiting = !texture.succeeded() && !upload.isFinished() && !activate.isFinished() && !retained.expired();
	finish_mesh.release();
	activate.wait();
	if (!waiting || !mesh.succeeded() || !mesh_ready || !retained.expired()) return 2;
	if (!upload.isFinished() || upload.succeeded() || activate.succeeded() || uploaded || activated) return 3;

	// Register a dependency after failure has already been published.
	const JobHandle late = jobs->scheduleChecked("Late", [&]
	{
		activated = true;
		return true;
	}, std::array{ mesh, texture });
	late.wait();
	if (late.succeeded() || activated) return 4;

	// A failed request must not poison the next scene or cancel queued work at shutdown.
	const JobHandle retry = jobs->scheduleChecked("Retry", [] { return true; });
	const JobHandle ready = jobs->schedule("Ready", [&] { activated = true; }, std::array{ mesh, retry });
	jobs->shutdown();
	if (!ready.succeeded() || !activated) return 5;
	jobs->shutdown();
	jobs.reset();
	if (!ready.succeeded() || activate.succeeded()) return 6;

	// Completed handles remain usable as dependencies after their owner has gone away.
	JobHandle skipped;
	bool ran = false;
	{
		auto next = core::JobManager::create(1);
		skipped = next->schedule("Skip failed scene", [&] { ran = true; }, std::array{ ready, activate });
	}
	if (!skipped.isFinished() || skipped.succeeded() || ran) return 7;
	if (!checkConcurrentShutdown()) return 8;

	std::puts("Scene jobs check passed");
}
