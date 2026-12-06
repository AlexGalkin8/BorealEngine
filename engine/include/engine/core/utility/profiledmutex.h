#pragma once

#include <mutex>
#include <source_location>

#ifdef BOREAL_PROFILING
#include "profilerinterface.h"
#endif


namespace core {

class ProfiledMutex
{
public:
#ifdef BOREAL_PROFILING
	explicit ProfiledMutex(const char* name, const std::source_location& location = std::source_location::current())
	{
		IProfiler* profiler = IProfiler::get();
		if (profiler)
		{
			profile_ = profiler->createMutexProfile(name, location);
		}
	}
#else
	explicit ProfiledMutex(const char*, const std::source_location& = std::source_location::current()) {}
#endif

	void lock()
	{
#ifdef BOREAL_PROFILING
		if (profile_)
		{
			profile_->recordWait();
		}
#endif
		mutex_.lock();
#ifdef BOREAL_PROFILING
		recordAcquisition();
#endif
	}

	bool try_lock()
	{
		if (!mutex_.try_lock())
		{
			return false;
		}
#ifdef BOREAL_PROFILING
		recordAcquisition();
#endif
		return true;
	}

	void unlock()
	{
#ifdef BOREAL_PROFILING
		if (profile_)
		{
			// Publish the release before a waiting thread can acquire the mutex.
			profile_->recordRelease();
		}
#endif
		mutex_.unlock();
	}

#ifdef BOREAL_PROFILING
private:
	void recordAcquisition()
	{
		if (profile_)
		{
			profile_->recordAcquisition();
		}
	}
#endif

private:
	std::mutex mutex_;
#ifdef BOREAL_PROFILING
	std::unique_ptr<IProfiler::MutexProfile> profile_;
#endif
};

}  // namespace core
