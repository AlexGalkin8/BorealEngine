#pragma once

#include "passmap.hpp"
#include <engine/render/raytracestats.h>


namespace engine {

inline constexpr char kRayTracingWindowName[] = "Ray Tracing";

// The first ten pages have a direct GPU counter. Shared and screen-space pages do not.
enum class TracePage
{
	kSky, kGi, kGiBounce, kGiSky, kGiSun, kGiPoint, kSpecular, kSpecularBounce, kSpecularSun, kSpecularPoint,
	kGeometry, kTraversal, kSsgi, kSsr, kCount
};

struct RayTracingWindow : DebugWindowState
{
	int collapsed = 0;
	bool counters = true;
	bool previews = true;
	bool expanded = false;
	render::EPassMapResource preview = render::EPassMapResource::kNone;
#ifdef BOREAL_PROFILING
	struct Frame
	{
		std::shared_ptr<const core::GpuFrameDiagnostics> gpu;
		render::RenderPassFrameStatus passes;
		std::optional<render::RayTraceStats> stats;
	};
	std::deque<Frame> frames;
#endif
};

}  // namespace engine
