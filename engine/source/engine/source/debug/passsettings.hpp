#pragma once

#include "../renderquality.hpp"
#include <engine/core/utility/profiler.h>

namespace render { class IRenderer; }
namespace scene { class Scene; }


namespace engine {

struct PassControls;
struct PassMapFrameSnapshot;


bool drawRenderQuality(render::RenderPassSettings& settings, RenderQualityScope scope, RenderQualityPreferences& preferences);
void drawGraphSettings(const PassControls& pass, scene::Scene& scene, render::IRenderer& renderer,
	bool& advanced_settings, RenderQualityPreferences& preferences);
void drawPassWindow(const PassControls& pass, scene::Scene& scene, render::IRenderer& renderer, bool& is_open, bool& pinned,
	bool& advanced_settings, RenderQualityPreferences& preferences
#ifdef BOREAL_PROFILING
	, const core::Profiler::Snapshot& timings, bool detailed_timings_enabled, const PassMapFrameSnapshot* frozen
#endif
);

}  // namespace engine
