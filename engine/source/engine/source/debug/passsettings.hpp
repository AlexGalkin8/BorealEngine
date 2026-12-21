#pragma once

#include "../lightingquality.hpp"
#include <engine/core/utility/profiler.h>

namespace render { class IRenderer; }
namespace scene { class Scene; }


namespace engine {

struct PassControls;


bool drawLightingQuality(render::RenderPassSettings& settings, LightingQualityScope scope);
void drawPassWindow(const PassControls& pass, scene::Scene& scene, render::IRenderer& renderer, bool& is_open, bool& pinned,
	bool& advanced_settings
#ifdef BOREAL_PROFILING
	, const core::Profiler::Snapshot& timings, bool detailed_timings_enabled
#endif
);

}  // namespace engine
