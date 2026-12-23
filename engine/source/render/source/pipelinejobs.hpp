#pragma once

#include <engine/core/jobs/jobmanager.h>

#include <array>
#include <cstdlib>
#include <string_view>


namespace render {

// Owner-thread scope. Factories must only touch independent outputs and the synchronized PSO cache.
// Join before consuming the outputs or destroying any captured inputs, including on early returns.
class PipelineJobs
{
public:
	explicit PipelineJobs(core::JobManager* jobs) : jobs_(core::JobManager::isWorkerThread() ? nullptr : jobs)
	{
		char mode[8]{};
		size_t size = 0;
		if (getenv_s(&size, mode, sizeof(mode), "BOREAL_PIPELINE_JOBS") == 0 && std::string_view(mode) == "off")
		{
			jobs_ = nullptr;
		}
	}

	~PipelineJobs() { wait(); }
	PipelineJobs(const PipelineJobs&) = delete;
	PipelineJobs& operator=(const PipelineJobs&) = delete;

	void schedule(std::string_view name, const std::function<void()>& work)
	{
		if (jobs_ && count_ < handles_.size())
		{
			handles_[count_] = jobs_->schedule(name, work);
			if (handles_[count_])
			{
				++count_;
				return;
			}
		}
		work();
	}

	bool finished() const
	{
		for (size_t i = 0; i < count_; ++i)
		{
			if (!handles_[i].isFinished())
			{
				return false;
			}
		}
		return true;
	}

	void wait()
	{
		while (count_)
		{
			handles_[--count_].wait();
		}
	}

private:
	core::JobManager* jobs_;
	std::array<core::JobHandle, 8> handles_;
	size_t count_ = 0;
};

}  // namespace render
