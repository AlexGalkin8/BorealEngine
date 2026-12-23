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

static thread_local bool is_job_worker = false;


#ifdef BOREAL_PROFILING

class JobTimeline
{
public:
	static void registerWorker(uint32_t index)
	{
		CpuTimeline::setThreadName("Worker " + std::to_string(index), "Job Workers", index);
	}

	void schedule(std::string_view name)
	{
		frame_id_ = FrameDiagnostics::current();
		id_ = next_id_.fetch_add(1, std::memory_order_relaxed);
		if (CpuTimeline::canRecordZone())
		{
			const CpuTimeline::Clock::time_point now = CpuTimeline::Clock::now();
			CpuTimeline::recordJobEvent(name, now, now, CpuTimeline::EZoneKind::kJobScheduled, id_);
		}
	}

	void run(std::string_view name, const std::function<void()>& work) const
	{
		// A delayed job belongs to its producer even if another iteration is already recording.
		std::optional<FrameDiagnostics> frame;
		if (frame_id_) frame.emplace(frame_id_);
		const ProfileScope scope(name, 0, std::source_location::current(), CpuTimeline::EZoneKind::kJobExecution, id_);
		work();
	}

	void wait(std::string_view name, const std::atomic<bool>& finished) const
	{
		if (!is_job_worker && CpuTimeline::canRecordZone() && !finished.load(std::memory_order_acquire))
		{
			const CpuTimeline::Clock::time_point begin = CpuTimeline::Clock::now();
			finished.wait(false, std::memory_order_acquire);
			CpuTimeline::recordJobEvent(name, begin, CpuTimeline::Clock::now(), CpuTimeline::EZoneKind::kJobWait, id_);
			return;
		}
		finished.wait(false, std::memory_order_acquire);
	}

private:
	inline static std::atomic<uint64_t> next_id_{ 1 };
	FrameId frame_id_ = 0;
	uint64_t id_ = 0;
};

#else

class JobTimeline
{
public:
	static void registerWorker(uint32_t) {}
	void schedule(std::string_view) {}
	void run(std::string_view, const std::function<void()>& work) const { work(); }
	void wait(std::string_view, const std::atomic<bool>& finished) const { finished.wait(false, std::memory_order_acquire); }
};

#endif


struct JobHandle::State
{
	const JobManager* owner = nullptr;
	std::string name;
	std::function<void()> work;
	std::vector<std::shared_ptr<State>> dependents;
	size_t remaining_dependencies = 0;
	std::atomic<bool> finished = false;
	JobTimeline timeline;
};


struct JobManager::Implementation
{
	void run(std::stop_token stop, uint32_t index);

	std::mutex mutex;
	std::condition_variable_any ready;
	std::deque<std::shared_ptr<JobHandle::State>> queue;
	bool stopping = false;
	std::vector<std::jthread> workers;
};


void JobManager::Implementation::run(std::stop_token stop, uint32_t index)
{
	is_job_worker = true;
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

		job->timeline.run(job->name, job->work);
		job->work = {};

		bool unblocked = false;
		{
			const std::lock_guard<std::mutex> lock(mutex);
			for (const std::shared_ptr<JobHandle::State>& dependent : job->dependents)
			{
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


void JobHandle::wait() const
{
	ASSERT_MSG_RETURN_VOID(state_, "Cannot wait on an invalid job handle");
	ASSERT_MSG_RETURN_VOID(!is_job_worker || isFinished(), "Worker jobs must express waits as dependencies");
	state_->timeline.wait(state_->name, state_->finished);
}


JobHandle::JobHandle(std::shared_ptr<State> state)
	: state_(std::move(state))
{
}


bool JobManager::isWorkerThread()
{
	return is_job_worker;
}


std::unique_ptr<JobManager> JobManager::create(uint32_t worker_count)
{
	ASSERT_MSG_RETURN_NULL(worker_count > 0, "JobManager requires at least one worker");
	return std::unique_ptr<JobManager>(new JobManager(worker_count));
}


JobManager::~JobManager()
{
	Implementation& impl = *implementation_;
	{
		const std::lock_guard<std::mutex> lock(impl.mutex);
		impl.stopping = true;
	}
	impl.ready.notify_all();
	impl.workers.clear();
}


JobHandle JobManager::schedule(std::string_view name, std::function<void()> work, std::span<const JobHandle> dependencies)
{
	ASSERT_MSG_RETURN_EMPTY(work, "Cannot schedule an empty job");

	Implementation& impl = *implementation_;
	std::shared_ptr<JobHandle::State> job = std::make_shared<JobHandle::State>();
	job->owner = this;
	job->name = name;
	job->work = std::move(work);

	bool queued = false;
	{
		const std::lock_guard<std::mutex> lock(impl.mutex);
		ASSERT_MSG_RETURN_EMPTY(!impl.stopping, "Cannot schedule a job while the manager is shutting down");

		for (const JobHandle& dependency : dependencies)
		{
			ASSERT_MSG_RETURN_EMPTY(dependency && (dependency.state_->owner == this || dependency.isFinished()),
				"Dependencies must belong to the same manager or be finished");
		}
		for (const JobHandle& dependency : dependencies)
		{
			if (!dependency.isFinished())
			{
				dependency.state_->dependents.push_back(job);
				++job->remaining_dependencies;
			}
		}
		queued = job->remaining_dependencies == 0;
		job->timeline.schedule(job->name);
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
		impl.workers.emplace_back([&impl, index](std::stop_token stop) { impl.run(stop, index); });
	}
}

}  // namespace core
