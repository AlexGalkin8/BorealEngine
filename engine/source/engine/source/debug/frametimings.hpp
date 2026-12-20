#pragma once

#include <engine/core/utility/profiler.h>


namespace engine {

// One snapshot for all open debug windows in a frame.
struct DebugFrameTimings
{
#ifdef BOREAL_PROFILING
	const core::Profiler::Snapshot& get()
	{
		if (!captured)
		{
			snapshot = core::Profiler::getSnapshot();
			captured = true;
		}
		return snapshot;
	}

	core::Profiler::Snapshot snapshot;
	bool captured = false;
#endif
};

}  // namespace engine
