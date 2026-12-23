#pragma once

#include "../renderquality.hpp"
#include <engine/core/utility/profiler.h>

namespace render { class IRenderer; }
namespace scene { class Scene; }


namespace engine {

struct PassControls;


bool drawRenderQuality(render::RenderPassSettings& settings, RenderQualityScope scope, RenderQualityPreferences& preferences);
void drawGraphSettings(const PassControls& pass, scene::Scene& scene, render::IRenderer& renderer,
	bool& advanced_settings, RenderQualityPreferences& preferences);

}  // namespace engine
