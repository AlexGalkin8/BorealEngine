#pragma once

#include "passmap.hpp"

#include <engine/core/utility/profiler.h>


namespace engine {

struct PassControls;
inline constexpr const char* kGraphQueues[] = { "Direct", "Compute", "Copy" };

void drawGraphLinkResource(const render::GraphRecording::Resource& resource,
	const render::GraphRecording::Access& producer, const render::GraphRecording::Access& consumer);
void drawGraphSchedule(const render::GraphRecording& graph);
void drawGraphResources(const render::GraphRecording& graph, const render::GraphRecording::Node& selected,
	render::IRenderer& renderer, bool frozen);
void drawGraphShaders(const render::GraphRecording& graph, const PassControls* pass, const render::RenderSettings& settings,
	const render::RenderPassFrameStatus& status, const render::GraphRecording::Node* selected = nullptr);
#ifdef BOREAL_PROFILING
bool matchesGraphPass(const PassControls& pass, const render::RenderSettings& settings,
	const render::RenderPassFrameStatus& status, std::string_view node);
void collectInspectionFrame(PassMapFrameState& state, const render::IRenderer& renderer);
void drawFrameSelection(PassMapFrameState& state, bool graph_toolbar = false);
void drawThreadActivity(const core::CpuTimeline::Frame& frame, const core::CpuTimeline::Frame* baseline);
#endif

}  // namespace engine
