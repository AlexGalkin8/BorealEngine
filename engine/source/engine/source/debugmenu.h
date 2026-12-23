#pragma once

#include <engine/core/utility/profiler.h>
#include "debug/passmap.hpp"
#include "renderquality.hpp"

#ifdef BOREAL_PROFILING
#include "profiling/cpumap.hpp"
#endif

#include <memory>
#include <string>
#include <string_view>
#include <vector>


struct ImFont;


namespace render {
class IRenderDevice;
class IRenderer;
struct RenderSettings;
}  // namespace render


namespace scene {
class Scene;
}  // namespace scene


namespace engine {

struct DebugFrameTimings;

class DebugMenu
{
public:
	DebugMenu(render::IRenderDevice& render_device, const std::vector<std::string>& scene_names,
		const std::string& active_scene_name);

	void configureGui(const std::string& settings_file_name, render::IRenderer& renderer);
	bool hasVisibleInterface() const;
	void toggle() { visible_ = !visible_; }
	bool shouldPauseOnFocusLost() const { return pause_on_focus_lost_; }
	bool isShowingProfileStats() const { return profile_stats_.isVisible(visible_); }
#ifdef BOREAL_PROFILING
	bool shouldCollectDetailedTimings() const;
	bool shouldCaptureCpuMap() const;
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
		float before_present_ms;
		float update_ms;
		float render_ms;
		float ui_ms;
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

	struct WindowState
	{
		bool open = false;
		bool pinned = false;
		bool advanced_settings = false;

		bool isVisible(bool menu_visible) const { return open && (menu_visible || pinned); }
		void drawMenuItem(const char* label);
	};

private:
	void drawLightControls(scene::Scene& scene);
	void drawProfileStats(const render::IRenderer& renderer, float menu_height, DebugFrameTimings& frame);
	bool isProfileAdvanced() const;
	void setProfileAdvanced(bool advanced);
	void configureLayout(const std::string& settings_file_name);
	WindowState* findWindowState(std::string_view name);
#ifdef BOREAL_PROFILING
	bool hasVisiblePassProfile() const;
#endif
	float drawMenuBar(scene::Scene& scene, render::IRenderer& renderer, MenuRequest& request);

private:
	render::IRenderDevice& render_device_;
	const std::vector<std::string>& scene_names_;
	const std::string& active_scene_name_;
	ImFont* profile_stats_font_ = nullptr;
	ImFont* pass_map_title_font_ = nullptr;
	std::string layout_ini_path_;
	RenderQualityPreferences quality_preferences_;

	bool pause_on_focus_lost_ = false;
	bool visible_ = false;
	bool show_point_light_positions_ = false;
	bool show_point_light_radius_ = false;
	int point_light_guide_number_ = 1;
#ifdef BOREAL_PROFILING
	bool detailed_timings_enabled_ = true;
	bool timing_trees_visible_ = false;
	WindowState cpu_map_window_;
	CpuMap cpu_map_;
#endif
	WindowState directional_light_;
	WindowState point_lights_;
	WindowState pass_map_;
	PassMapFocus pass_map_focus_;
	PassMapNavigation pass_map_navigation_;
	PassMapFrameState pass_map_frame_;
	WindowState profile_stats_;
	WindowState imgui_metrics_;
	std::vector<WindowState> pass_windows_;
	std::unique_ptr<Statistics> statistics_;
};

}  // namespace engine
