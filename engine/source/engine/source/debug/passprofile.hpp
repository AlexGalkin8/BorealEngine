#pragma once

#include "passmap.hpp"
#include <engine/core/utility/profiler.h>
#include <span>

namespace render { struct RenderSettings; }


namespace engine {

float getPassMapGpuMilliseconds(const PassMapGpuTiming& timing, bool show_average);
bool hasPassMapGpuTime(const PassMapGpuTiming& timing, float milliseconds);
PassMapGpuTiming getGiGpuTiming(const render::RenderPassFrameStatus& statuses, const PassMapGpuTimings& timings);
void drawBvhStats(render::IRenderer& renderer);
void drawGiRayStats(render::IRenderer& renderer);


#ifdef BOREAL_PROFILING
void drawTimingTree(const core::Profiler::Timings& timings);
void updatePassMapGpuTimings(std::span<PassMapGpuTiming> cached_timings, const core::Profiler::Snapshot& timings,
	const render::RenderSettings& settings, const render::RenderPassFrameStatus& frame);
void drawPassProfile(const PassControls& pass, const render::IRenderer& renderer, const core::Profiler::Snapshot& timings,
	bool detailed_timings_enabled, const PassMapFrameSnapshot* frozen);
#endif

}  // namespace engine
