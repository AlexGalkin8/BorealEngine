#pragma once

#include "passmap.hpp"
#include <engine/core/utility/profiler.h>

namespace render { struct RenderSettings; }


namespace engine {

void drawBvhStats(render::IRenderer& renderer, bool& sample_traversal);
void drawGiRayStats(render::IRenderer& renderer);


#ifdef BOREAL_PROFILING
void drawPassProfile(const PassControls& pass, const render::IRenderer& renderer, const core::Profiler::Snapshot& timings,
	bool detailed_timings_enabled, const PassMapFrameSnapshot* frozen);
#endif

}  // namespace engine
