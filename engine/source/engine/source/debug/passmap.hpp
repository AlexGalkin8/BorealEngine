#pragma once

#include <engine/render/passmapresources.h>
#include <engine/render/renderpassstatus.h>
#include <array>
#include <optional>
#include <string_view>

struct ImFont;
namespace render { class IRenderer; class IRenderDevice; }


namespace engine {

struct PassControls;


inline constexpr float kPassMapMinimumZoom = 0.08f;
inline constexpr float kPassMapMaximumZoom = 2.5f;
inline constexpr std::string_view kPassMapTabNames[] = { "Frame", "Postprocess", "Render Graph" };
inline constexpr std::string_view kPassMapStatusNames[] = { "All", "Executed", "Skipped" };
inline constexpr std::string_view kPassMapDependencyNames[] = { "Both", "Upstream", "Downstream" };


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
	kRenderGraph,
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


const PassControls* drawPassMap(render::IRenderer& renderer, render::IRenderDevice& device, bool& open, bool& pinned, PassMapFrameState& frame,
	PassMapFocus& focus, PassMapNavigation& navigation, ImFont* title_font);

}  // namespace engine
