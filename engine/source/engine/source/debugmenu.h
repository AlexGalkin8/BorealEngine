#pragma once

#include <engine/core/utility/profiler.h>
#include <engine/render/rendersettings.h>
#include "debug/passmap.hpp"
#include "debug/raytracing.hpp"
#include "renderquality.hpp"

#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>


struct ImFont;


namespace render {
class IRenderDevice;
class IRenderer;
}  // namespace render


namespace scene {
class Scene;
}  // namespace scene


namespace engine {


class DebugMenu
{
public:
	DebugMenu(render::IRenderDevice& render_device, const std::vector<std::string>& scene_names,
		const std::string& active_scene_name);

	void configureGui(const std::string& settings_file_name, render::IRenderer& renderer);
	void updateDebugView(render::IRenderer& renderer);
	bool hasVisibleInterface() const;
	bool isOpen() const { return visible_ || target_viewer_; }
	void toggle();
	float getUiScale(uint32_t width, uint32_t height) const;
	bool shouldPauseOnFocusLost() const { return pause_on_focus_lost_; }
	bool isShowingProfileStats() const { return profile_stats_.isVisible(visible_); }
#ifdef BOREAL_PROFILING
	bool shouldCollectDetailedTimings() const;
	bool shouldCaptureFrameDiagnostics() const;
#endif
	void recordFrameInterval(float seconds, core::TimingStatistics::Clock::time_point now);
	void discardPendingFrameTiming();

	enum class EFrameEvent
	{
		kSceneLoadScheduled,
		kSceneActivated,
		kSceneLoadFailed,
		kRenderTargetsResized,
		kGpuCaptureStarted,
	};

	void recordFrameEvent(EFrameEvent type, std::string_view detail = {});

	struct CpuFrameTimes
	{
		float work_ms;
		float update_ms;
		float render_ms;
		float ui_ms;
		float pacing_ms;
		float present_ms;
	};

	void recordCpuTimes(const CpuFrameTimes& times);

	struct MenuRequest
	{
		std::string scene_name;
		bool restart_level = false;
		bool reload_shaders = false;
	};

	MenuRequest draw(scene::Scene& scene, render::IRenderer& renderer);
	void handleLightGuideClick(scene::Scene& scene);
	void drawLightGuides(const scene::Scene& scene) const;
	~DebugMenu();

private:
	class Statistics;
	enum class EReset { kNone, kLayout, kAll };

	using WindowState = DebugWindowState;

private:
	void clearTimingHistory();
	void drawRayTracing(scene::Scene& scene, render::IRenderer& renderer);
	void drawLightControls(scene::Scene& scene);
	void drawProfileStats(const render::IRenderer& renderer, float menu_height);
	bool isProfileAdvanced() const;
	void resetProfileView();
	void setProfileAdvanced(bool advanced);
	void rememberRenderOptions(const render::RenderSettings& current, const render::RenderSettings& previous);
	void restoreRenderOptions(render::IRenderer& renderer);
	void resetSettings(render::IRenderer& renderer, bool all);
	bool confirmReset(render::IRenderer& renderer);
	void configureLayout(const std::string& settings_file_name);
	WindowState* findWindowState(std::string_view name);
#ifdef BOREAL_PROFILING
	bool hasVisiblePassProfile() const;
#endif
	void drawUiMenu();
	float drawMenuBar(scene::Scene& scene, render::IRenderer& renderer, MenuRequest& request);

private:
	render::IRenderDevice& render_device_;
	const std::vector<std::string>& scene_names_;
	const std::string& active_scene_name_;
	GraphFonts graph_fonts_;
	ImFont* stats_font_ = nullptr;
	ImFont* menu_bar_font_ = nullptr;
	ImFont* menu_item_font_ = nullptr;
	std::string layout_ini_path_;
	RenderQualityPreferences quality_preferences_;
	std::map<std::string, std::string, std::less<>> render_options_;
	EReset reset_request_ = EReset::kNone;
	bool about_visible_ = false;
	render::RenderSettings initial_settings_;

	bool pause_on_focus_lost_ = false;
	static constexpr int kMinimumScale = 75;
	static constexpr int kMaximumScale = 200;
	bool auto_scale_ = true;
	int manual_scale_percent_ = 100;
	void drawTargetViewer(render::IRenderer& renderer, float top);
	bool target_viewer_ = false;
	bool pixel_inspector_ = false;
	bool visible_ = false;
	bool show_point_light_positions_ = false;
	bool show_point_light_radius_ = false;
	int point_light_guide_number_ = 1;
	bool detailed_timings_enabled_ = true;
	WindowState directional_light_;
	WindowState point_lights_;
	RayTracingWindow ray_tracing_;
	WindowState pass_map_;
	PassMapNavigation pass_map_navigation_;
	PassMapFrameState pass_map_frame_;
	WindowState profile_stats_;
	bool simple_memory_open_ = false;
	bool memory_peak_ = false;
	char resource_filter_[96]{};
	float advanced_width_ = 820.f;
	float advanced_height_ = 540.f;
	std::vector<WindowState> pass_windows_;
	std::unique_ptr<Statistics> statistics_;
};

}  // namespace engine
