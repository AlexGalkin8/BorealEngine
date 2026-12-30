#include <engine/core/jobs/jobmanager.h>

#include <engine/core/utility/assert.h>
#include <engine/core/utility/profiler.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif


namespace core {

static thread_local const JobManager* worker_owner = nullptr;


#ifdef BOREAL_PROFILING

class JobTimeline
{
public:
	static void registerWorker(uint32_t index)
	{
		CpuTimeline::setThreadName("Worker " + std::to_string(index), "Job Workers", index);
	}

	void setName(std::string_view name) { name_ = name; }

	void schedule()
	{
		frame_id_ = FrameDiagnostics::current();
		id_ = next_id_.fetch_add(1, std::memory_order_relaxed);
		if (CpuTimeline::canRecordZone())
		{
			const CpuTimeline::Clock::time_point now = CpuTimeline::Clock::now();
			CpuTimeline::recordJobEvent(name_, now, now, CpuTimeline::EZoneKind::kJobScheduled, id_);
		}
	}

	void run(const std::function<void()>& work) const
	{
		// A delayed job belongs to its producer even if another iteration is already recording.
		std::optional<FrameDiagnostics> frame;
		if (frame_id_) frame.emplace(frame_id_);
		const ProfileScope scope(name_, 0, std::source_location::current(), CpuTimeline::EZoneKind::kJobExecution, id_);
		work();
	}

	void wait(const std::atomic<bool>& finished) const
	{
		if (!worker_owner && CpuTimeline::canRecordZone() && !finished.load(std::memory_order_acquire))
		{
			const CpuTimeline::Clock::time_point begin = CpuTimeline::Clock::now();
			finished.wait(false, std::memory_order_acquire);
			CpuTimeline::recordJobEvent(name_, begin, CpuTimeline::Clock::now(), CpuTimeline::EZoneKind::kJobWait, id_);
			return;
		}
		finished.wait(false, std::memory_order_acquire);
	}

private:
	inline static std::atomic<uint64_t> next_id_{ 1 };
	std::string name_;
	FrameId frame_id_ = 0;
	uint64_t id_ = 0;
};

#else

class JobTimeline
{
public:
	static void registerWorker(uint32_t) {}
	void setName(std::string_view) {}
	void schedule() {}
	void run(const std::function<void()>& work) const { work(); }
	void wait(const std::atomic<bool>& finished) const { finished.wait(false, std::memory_order_acquire); }
};

#endif


struct JobHandle::State
{
	const JobManager* owner = nullptr;
	std::function<void()> work;
	std::vector<std::shared_ptr<State>> dependents;
	size_t remaining_dependencies = 0;
	bool failed = false;
	std::atomic<bool> finished = false;
	JobTimeline timeline;
};


struct JobManager::Implementation
{
	void run(std::stop_token stop, uint32_t index);

	std::mutex mutex;
	std::condition_variable_any ready;
	std::deque<std::shared_ptr<JobHandle::State>> queue;
	std::once_flag shutdown_once;
	bool stopping = false;
	std::vector<std::jthread> workers;
};


void JobManager::Implementation::run(std::stop_token stop, uint32_t index)
{
	JobTimeline::registerWorker(index);
#ifdef _WIN32
	const std::wstring name = L"Boreal Job Worker " + std::to_wstring(index);
	SetThreadDescription(GetCurrentThread(), name.c_str());
#endif

	for (;;)
	{
		std::shared_ptr<JobHandle::State> job;
		{
			std::unique_lock<std::mutex> lock(mutex);
			ready.wait(lock, stop, [this]() { return stopping || !queue.empty(); });
			if (queue.empty())
			{
				return;
			}

			job = std::move(queue.front());
			queue.pop_front();
		}

		if (!job->failed)
		{
			job->timeline.run(job->work);
		}
		job->work = {};

		bool unblocked = false;
		{
			const std::lock_guard<std::mutex> lock(mutex);
			for (const std::shared_ptr<JobHandle::State>& dependent : job->dependents)
			{
				// Even failed batches retain their inputs until the last sibling releases its captures.
				dependent->failed |= job->failed;
				if (--dependent->remaining_dependencies == 0)
				{
					queue.push_back(dependent);
					unblocked = true;
				}
			}
			job->dependents.clear();
			job->finished.store(true, std::memory_order_release);
		}
		job->finished.notify_all();
		if (unblocked)
		{
			ready.notify_all();
		}
	}
}


bool JobHandle::isFinished() const
{
	return state_ && state_->finished.load(std::memory_order_acquire);
}


bool JobHandle::succeeded() const
{
	return isFinished() && !state_->failed;
}


void JobHandle::wait() const
{
	ASSERT_MSG_RETURN_VOID(state_, "Cannot wait on an invalid job handle");
	ASSERT_MSG_RETURN_VOID(!worker_owner || isFinished(), "Worker jobs must express waits as dependencies");
	state_->timeline.wait(state_->finished);
}


JobHandle::JobHandle(std::shared_ptr<State> state)
	: state_(std::move(state))
{
}


bool JobManager::isWorkerThread()
{
	return worker_owner != nullptr;
}


std::unique_ptr<JobManager> JobManager::create(uint32_t worker_count)
{
	ASSERT_MSG_RETURN_NULL(worker_count > 0, "JobManager requires at least one worker");
	return std::unique_ptr<JobManager>(new JobManager(worker_count));
}


JobManager::~JobManager()
{
	shutdown();
}


void JobManager::shutdown()
{
	ASSERT_MSG_RETURN_VOID(worker_owner != this, "Workers cannot join their own job manager");
	Implementation& impl = *implementation_;
	// All callers must wait for the last worker to release its captures.
	std::call_once(impl.shutdown_once, [&impl]()
	{
		{
			const std::lock_guard<std::mutex> lock(impl.mutex);
			impl.stopping = true;
		}
		impl.ready.notify_all();
		impl.workers.clear();
	});
}


JobHandle JobManager::schedule(std::string_view name, std::function<void()> work, std::span<const JobHandle> dependencies)
{
	ASSERT_MSG_RETURN_EMPTY(work, "Cannot schedule an empty job");

	auto job = std::make_shared<JobHandle::State>();
	job->work = std::move(work);
	return enqueue(name, std::move(job), dependencies);
}


JobHandle JobManager::scheduleChecked(std::string_view name, std::function<bool()> work, std::span<const JobHandle> dependencies)
{
	ASSERT_MSG_RETURN_EMPTY(work, "Cannot schedule an empty job");
	auto job = std::make_shared<JobHandle::State>();
	// The state owns the callback and remains alive until the worker releases it.
	job->work = [state = job.get(), work = std::move(work)] { state->failed = !work(); };
	return enqueue(name, std::move(job), dependencies);
}


JobHandle JobManager::enqueue(std::string_view name, std::shared_ptr<JobHandle::State> job, std::span<const JobHandle> dependencies)
{
	Implementation& impl = *implementation_;
	job->owner = this;
	job->timeline.setName(name);

	bool queued = false;
	{
		const std::lock_guard<std::mutex> lock(impl.mutex);
		if (impl.stopping) return {};

		for (const JobHandle& dependency : dependencies)
		{
			ASSERT_MSG_RETURN_EMPTY(dependency && (dependency.state_->owner == this || dependency.isFinished()),
				"Dependencies must belong to the same manager or be finished");
		}
		for (const JobHandle& dependency : dependencies)
		{
			if (dependency.isFinished())
			{
				job->failed |= dependency.state_->failed;
			}
			else
			{
				dependency.state_->dependents.push_back(job);
				++job->remaining_dependencies;
			}
		}
		queued = job->remaining_dependencies == 0;
		job->timeline.schedule();
		if (queued)
		{
			impl.queue.push_back(job);
		}
	}
	if (queued)
	{
		impl.ready.notify_one();
	}
	return JobHandle(std::move(job));
}


JobManager::JobManager(uint32_t worker_count)
	: implementation_(std::make_unique<Implementation>())
{
	Implementation& impl = *implementation_;
	impl.workers.reserve(worker_count);
	for (uint32_t index = 0; index < worker_count; ++index)
	{
		impl.workers.emplace_back([this, &impl, index](std::stop_token stop)
		{
			worker_owner = this;
			impl.run(stop, index);
		});
	}
}

}  // namespace core
