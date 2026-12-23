#pragma once

#include <engine/core/utility/cputimeline.h>
#include <engine/render/passmapresources.h>
#include <engine/render/renderpassstatus.h>
#include <array>
#include <chrono>
#include <deque>
#include <vector>
#include <memory>
#include <optional>
#include <set>
#include <string_view>
#include <string>

struct ImFont;
namespace scene { class Scene; }
namespace render { class IRenderer; }


namespace engine {

struct PassControls;


inline constexpr char kRenderGraphWindowName[] = "Render Graph";
inline constexpr float kPassMapMinimumZoom = 0.08f;
inline constexpr float kPassMapMaximumZoom = 2.5f;

struct GraphFonts
{
	ImFont* title = nullptr;
	ImFont* label = nullptr;
	ImFont* number = nullptr;
	ImFont* emphasis = nullptr;
};


struct PassMapNavigation
{
	float zoom = 1.0f;
	float offset_x = 0.0f;
	float offset_y = 0.0f;
	bool fit_pending = false;
	bool all_links = false;
	bool sync_only = false;
	std::string hover_source;
	std::string link_from, link_to;
	std::string focus;
	std::set<std::string> expanded;
	std::string inspected;
	bool advanced = false;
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
	PassMapGpuTimings gpu_timings{};
	bool timings_ready = false;
	std::shared_ptr<const core::CpuTimeline::Frame> cpu;
	std::chrono::steady_clock::time_point captured = std::chrono::steady_clock::now();
};


struct PassTimingBucket
{
	int64_t interval = 0;
	std::vector<float> values;
	double sum = 0;
	double peak = -1;
	float minimum = 0;
	std::shared_ptr<const PassMapFrameSnapshot> peak_frame;
};


struct PassTimingWindow
{
	std::deque<PassTimingBucket> buckets;
	double position = 0;
};


struct PassTimingHistory
{
	std::string key;
	uint64_t last_frame = 0;
	std::array<PassTimingWindow, 4> windows;
	PassTimingWindow frames;
	bool by_frame = true;
	int frame_range = 3;
	std::optional<PassTimingWindow> paused;
	float scale = 0;
	int range = 2;
	bool fixed_scale = false;
};


struct PassMapFrameState
{
	std::optional<PassMapFrameSnapshot> frozen;
	std::optional<PassMapFrameSnapshot> baseline;
	std::deque<PassMapFrameSnapshot> history;
	PassTimingHistory plot;
};


struct RenderQualityPreferences;

void drawPassMap(render::IRenderer& renderer, scene::Scene& scene, RenderQualityPreferences& preferences, bool& open, bool& pinned,
	PassMapFrameState& frame, PassMapNavigation& navigation, const GraphFonts& fonts);

}  // namespace engine
