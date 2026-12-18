#pragma once

#include <engine/core/utility/profiler.h>
#include <engine/render/passmapresources.h>
#include <engine/render/renderpassstatus.h>

#ifdef BOREAL_PROFILING
#include "profiling/cpumap.hpp"
#endif

#include <array>

#include <memory>
#include <optional>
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

struct PassMapFocus
{
	render::ERenderPass pass = render::ERenderPass::kCount;
	render::EPassMapResource resource = render::EPassMapResource::kNone;

	bool isActive() const { return pass != render::ERenderPass::kCount || resource != render::EPassMapResource::kNone; }
	void setPass(render::ERenderPass selected) { *this = { selected, render::EPassMapResource::kNone }; }
	void setResource(render::EPassMapResource selected) { *this = { render::ERenderPass::kCount, selected }; }
};


struct PassMapCanvasView
{
	float zoom = 1.0f;
	float offset_x = 0.0f;
	float offset_y = 0.0f;
	bool dragging = false;
	bool fit_pending = false;
};


enum class EPassMapTab
{
	kFrame,
	kPostprocess,
	kNone,
};


enum class EPassMapDependencyMode
{
	kBoth,
	kUpstream,
	kDownstream,
};


enum class EPassMapStatusFilter
{
	kAll,
	kExecuted,
	kSkipped,
};


struct PassMapNavigation
{
	bool gi_expanded = false;
	std::array<PassMapCanvasView, 2> views{};
	EPassMapTab active_tab = EPassMapTab::kFrame;
	EPassMapTab requested_tab = EPassMapTab::kNone;
	EPassMapDependencyMode dependency_mode = EPassMapDependencyMode::kBoth;
	EPassMapStatusFilter status_filter = EPassMapStatusFilter::kAll;
	bool color_gpu_load = false;
	uint32_t preview_link = 0;

	PassMapCanvasView& getView(EPassMapTab tab) { return views[static_cast<size_t>(tab)]; }
};


struct PassMapGpuTiming
{
	uint64_t frame = 0;
	float milliseconds = 0.0f;
	float average_milliseconds = 0.0f;
	uint32_t sample_count = 0;
	const char* primary_path = nullptr;
};


using PassMapGpuTimings = std::array<PassMapGpuTiming, render::kRenderPassCount>;

struct PassMapFrameSnapshot
{
	render::RenderPassFrameStatus statuses;
	render::PassMapResourceInfos resources;
	render::PassMapFrameGraph graph;
	PassMapGpuTimings gpu_timings;
};


struct PassMapFrameState
{
	PassMapGpuTimings gpu_timings{};
	std::optional<PassMapFrameSnapshot> frozen;
};


class DebugMenu
{
public:
	DebugMenu(render::IRenderDevice& render_device, const std::vector<std::string>& scene_names,
		const std::string& active_scene_name);

	void configureGui(const std::string& settings_file_name);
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

	struct SceneRequest
	{
		std::string scene_name;
		bool restart_level = false;
	};

	SceneRequest draw(scene::Scene& scene, render::IRenderer& renderer);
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
	void configureLayout(const std::string& settings_file_name);
	WindowState* findWindowState(std::string_view name);
#ifdef BOREAL_PROFILING
	bool hasVisiblePassProfile() const;
#endif
	float drawMenuBar(scene::Scene& scene, render::IRenderer& renderer, SceneRequest& scene_request);

private:
	render::IRenderDevice& render_device_;
	const std::vector<std::string>& scene_names_;
	const std::string& active_scene_name_;
	ImFont* profile_stats_font_ = nullptr;
	ImFont* pass_map_title_font_ = nullptr;
	std::string layout_ini_path_;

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
