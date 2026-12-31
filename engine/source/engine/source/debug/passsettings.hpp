#pragma once

#include "../renderquality.hpp"
#include <engine/core/utility/profiler.h>

namespace render { class IRenderer; }
namespace scene { class Scene; }


namespace engine {

struct PassControls;
enum class TracePage;


const char* unavailableView(render::EDebugRenderView view, const render::IndirectDiffuseSettings& diffuse);
void drawSkyIntensity(scene::Scene& scene);
bool drawTraceSettings(TracePage page, scene::Scene& scene, render::IRenderer& renderer, render::RenderPassSettings& settings);
bool drawTraceDenoiser(TracePage page, render::RenderPassSettings& settings);
void drawDenoisers(render::IRenderer& renderer);
bool drawRenderQuality(const render::IRenderer& renderer, render::RenderPassSettings& settings, RenderQualityScope scope,
	RenderQualityPreferences& preferences);
void drawGraphSettings(const PassControls& pass, scene::Scene& scene, render::IRenderer& renderer,
	bool& advanced_settings, RenderQualityPreferences& preferences);

}  // namespace engine
