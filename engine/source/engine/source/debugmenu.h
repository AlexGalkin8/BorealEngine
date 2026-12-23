#pragma once

#include <engine/core/utility/profiler.h>
#include "debug/passmap.hpp"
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
struct RenderSettings;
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
	bool hasVisibleInterface() const;
	bool isOpen() const { return visible_; }
	void toggle() { visible_ = !visible_; }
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

	using WindowState = DebugWindowState;

private:
	void drawLightControls(scene::Scene& scene);
	void drawProfileStats(const render::IRenderer& renderer, float menu_height);
	bool isProfileAdvanced() const;
	void setProfileAdvanced(bool advanced);
	std::map<std::string, std::string, std::less<>> render_options_;
	void rememberRenderOptions(const render::RenderSettings& current, const render::RenderSettings& previous);
	void restoreRenderOptions(render::IRenderer& renderer);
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
	GraphFonts graph_fonts_;
	ImFont* stats_font_ = nullptr;
	ImFont* menu_bar_font_ = nullptr;
	ImFont* menu_item_font_ = nullptr;
	std::string layout_ini_path_;
	RenderQualityPreferences quality_preferences_;

	bool pause_on_focus_lost_ = false;
	bool visible_ = false;
	bool show_point_light_positions_ = false;
	bool show_point_light_radius_ = false;
	int point_light_guide_number_ = 1;
#ifdef BOREAL_PROFILING
	bool detailed_timings_enabled_ = true;
#endif
	WindowState directional_light_;
	WindowState point_lights_;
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
