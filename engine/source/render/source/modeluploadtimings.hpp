#pragma once

#include <chrono>


namespace render {

struct ModelUploadTimings
{
	double pixel_packing_ms = 0.0;
	double mip_generation_ms = 0.0;
	double texture_creation_ms = 0.0;
	double buffer_creation_ms = 0.0;
	double buffer_upload_ms = 0.0;
	double texture_staging_ms = 0.0;
	double texture_submit_ms = 0.0;
	double texture_wait_ms = 0.0;
	double fence_wait_ms = 0.0;

	inline static thread_local ModelUploadTimings* current = nullptr;
};


#ifndef BOREAL_DEPLOY
class ModelUploadTimingScope
{
public:
	explicit ModelUploadTimingScope(ModelUploadTimings& timings)
		: previous_(ModelUploadTimings::current)
	{
		ModelUploadTimings::current = &timings;
	}

	~ModelUploadTimingScope() { finish(); }

	ModelUploadTimingScope(const ModelUploadTimingScope&) = delete;
	ModelUploadTimingScope& operator=(const ModelUploadTimingScope&) = delete;

	void finish()
	{
		if (active_)
		{
			ModelUploadTimings::current = previous_;
			active_ = false;
		}
	}

private:
	ModelUploadTimings* previous_;
	bool active_ = true;
};
#endif


class ModelUploadTimer
{
public:
	explicit ModelUploadTimer([[maybe_unused]] double ModelUploadTimings::* counter)
	{
#ifndef BOREAL_DEPLOY
		if (ModelUploadTimings::current)
		{
			total_ = &(ModelUploadTimings::current->*counter);
			start_ = Clock::now();
		}
#endif
	}

	~ModelUploadTimer() { finish(); }

	ModelUploadTimer(const ModelUploadTimer&) = delete;
	ModelUploadTimer& operator=(const ModelUploadTimer&) = delete;

	void finish()
	{
#ifndef BOREAL_DEPLOY
		if (total_)
		{
			*total_ += std::chrono::duration<double, std::milli>(Clock::now() - start_).count();
			total_ = nullptr;
		}
#endif
	}

private:
#ifndef BOREAL_DEPLOY
	using Clock = std::chrono::steady_clock;
	Clock::time_point start_{};
	double* total_ = nullptr;
#endif
};

}  // namespace render
