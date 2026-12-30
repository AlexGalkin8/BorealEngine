#pragma once

#include <engine/core/utility/assert.h>
#include <engine/core/utility/profiler.h>
#include <engine/render/renderer.h>

#include <exception>
#include <semaphore>
#include <thread>


namespace engine {

// One recording at a time. Main may simulate the next frame until it needs the device or render caches.
class RenderThread final
{
public:
	RenderThread() : worker_([this] { run(); }) {}
	RenderThread(const RenderThread&) = delete;
	RenderThread& operator=(const RenderThread&) = delete;

	~RenderThread()
	{
		ready_.release();
		worker_.join();
	}

	template<typename MainWork>
	void render(const render::IRenderer::RecordFrame& record, MainWork main_work)
	{
		ASSERT_MSG_RETURN_VOID(!pending_, "Join the current recording before scheduling another frame");
		record_ = &record;
		pending_ = true;
		ready_.release();
		try
		{
			main_work();
		}
		catch (...)
		{
			join();
			throw;
		}
		wait();
	}

	// Main thread only. An explicit device access also ends the overlap.
	void wait()
	{
		if (!pending_) return;
		PROFILE_CPU("Wait for render thread");
		join();
		if (failure_) std::rethrow_exception(failure_);
	}

private:
	void join()
	{
		if (!pending_) return;
		done_.acquire();
		pending_ = false;
	}

	void run()
	{
#ifdef BOREAL_PROFILING
		core::CpuTimeline::setThreadName("Render Thread");
#endif
		for (;;)
		{
			ready_.acquire();
			if (!record_) return;
			failure_ = nullptr;
			try
			{
				PROFILE_CPU("Render scene");
				(*record_)();
			}
			catch (...)
			{
				failure_ = std::current_exception();
			}
			record_ = nullptr;
			done_.release();
		}
	}

	std::binary_semaphore ready_{0};
	std::binary_semaphore done_{0};
	const render::IRenderer::RecordFrame* record_ = nullptr;
	bool pending_ = false;
	std::exception_ptr failure_;
	std::thread worker_;
};

}  // namespace engine
